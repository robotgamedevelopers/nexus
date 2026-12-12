// One durable-ack window. Model the writer's return and intact prefix on
// recovery. Use the real action list, outbox, Applier and Sessions codec.
// No clock, sockets or filesystem store. The final argument is optional:
// link_writer_walk SEED BATCHES OUT.tla [--faulty-transport|--faulty-early]
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "fake_mosh.h"
#include "sync/actions.h"
#include "sync/sessions.h"

namespace {
using namespace nexus::sync;
using Count = std::uint64_t;

void writeNumbers(std::ostream& out, const std::vector<Action>& actions) {
    out << "<<";
    const char* sep = "";
    for (const auto& action : actions) {
        out << sep << action.num;
        sep = ", ";
    }
    out << ">>";
}

struct Walk {
    std::ostream& out;
    const std::string& fault;
    Actions wire{};
    ActionOutbox window{};
    Applier server{};
    std::vector<Action> done{};
    bool writing = false;

    void record(const char* op, Count a = 0, Count b = 0) {
        out << "[op |-> \"" << op << "\", a |-> " << a << ", b |-> " << b
            << ", issued |-> " << wire.next() - 1 << ", applied |-> " << server.applied()
            << ", durable |-> " << server.durable() << ", writing |-> " << (writing ? "TRUE" : "FALSE")
            << ", transport |-> " << wire.first() - 1 << ", first |-> " << window.first()
            << ", retained |-> ";
        writeNumbers(out, window.held());
        out << ", done |-> ";
        writeNumbers(out, done);
        out << "]";
    }

    void step(const char* op, Count a = 0, Count b = 0) {
        out << ",\n";
        record(op, a, b);
    }

    void issue() {
        wire.add(Action{});
        window.retain(wire.held().back());
        step("issue");
    }

    void deliver(Count first, Count last) {
        std::vector<Action> range;
        for (const auto& action : window.held()) {
            if (action.num >= first && action.num <= last) range.push_back(action);
        }
        for (const auto& action : server.apply(range)) done.push_back(action);
        step("deliver", first, last);
    }

    void submit() {
        writing = true;
        if (fault == "--faulty-early") server.commit(server.applied());
        step("submit");
    }

    void ack() {
        const Actions prefix(server.applied() + 1);
        wire.subtract(&prefix);
        if (fault == "--faulty-transport") {
            Sessions wrong;
            wrong.setNextAction(wire.first());
            window.observe(wrong);
        }
        step("ack");
    }

    void observe(Count next) {
        Sessions state;
        state.setNextAction(next);
        Sessions read;
        read.apply_string(state.init_diff());
        window.observe(read);
        step("observe", next);
    }

    void recover(Count kept) {
        writing = false;
        server = Applier(kept);
        done.resize(kept);
        wire = Actions(window.first());
        for (const auto& action : window.held()) wire.add(action);
        step("recover", kept);
    }

    void complete() {
        server.commit(server.applied());
        writing = false;
        step("complete");
    }

    void batch(nexus::test::Rng& rng, int round) {
        const Count old = server.durable();
        const Count n = 2 + rng.below(3);
        for (Count i = 0; i < n; ++i) issue();
        deliver(old + 2, old + n); // gap
        deliver(old + 1, old + n);
        deliver(old + 1, old + n); // repeat
        submit();
        ack();
        if (!fault.empty()) {
            // Emit one row beyond the expected divergence, without using a
            // deliberately damaged outbox as the basis of a later replay.
            observe(old + 1);
            return;
        }
        issue();                   // window input while the writer is busy
        observe(old + 1);          // cached durable state
        observe(0);                // absent counter
        observe(wire.next() + 1);  // beyond anything this window issued
        // Include no surviving record, a torn batch and a full write
        // without a reply. The fourth case is a normal completion.
        switch (round % 4) {
            case 0: recover(old); break;
            case 1: recover(old + 1 + rng.below(n - 1)); break;
            case 2: recover(old + n); break;
            default: complete(); break;
        }
        deliver(window.first(), wire.next() - 1);
        submit();
        complete();
        observe(server.durable() + 1);
        observe(old + 1);          // stale state cannot roll the outbox back
    }
};
} // namespace

int main(int argc, char** argv) {
    if (argc != 4 && argc != 5) return 2;
    const std::string fault = argc == 5 ? argv[4] : "";
    if (!fault.empty() && fault != "--faulty-transport" && fault != "--faulty-early") return 2;
    const int batches = std::atoi(argv[2]);
    if (batches <= 0) return 2;
    nexus::test::Rng rng{std::strtoull(argv[1], nullptr, 10)};
    std::ofstream out(argv[3]);
    out << "---- MODULE LinkWriterTraceData ----\nTrace == <<\n";
    Walk walk{out, fault};
    walk.record("init");
    for (int round = 0; round < batches; ++round) {
        walk.batch(rng, round);
        if (!fault.empty()) break;
    }
    out << "\n>>\n====\n";
    out.close();
    return out ? 0 : 1;
}
