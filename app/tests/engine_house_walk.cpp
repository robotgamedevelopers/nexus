// The walk whose traces app/engine/models/EngineHouseTrace.tla checks: the real House over a disk in memory that
// outlives a server, the engine's own pass (app/engine/house_pass.h) and a real BusEngine over a store that outlives it
// too. A crash drops the House and the bus and starts new ones over what is stored, at any point of a pass.
//
//   app_engine_house_walk SEED STEPS OUT.tla [--faulty-early | --faulty-wrongbuild | --faulty-twice]
//
// It goes on until it has written STEPS states, then ends with a server that lists e1 and e2 and nothing failing. The
// faulty walks are what the spec must refuse: a receipt for a report the disk refused, a build said to list a fix it
// does not hold, and a tell sent under a new id each time.
#include "app/broker/house.h"
#include "app/bus/bus.h"
#include "app/engine/house_pass.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace house = nexus::app::house;
namespace bus = nexus::app::bus;

const std::vector<std::string> kAIs{"a1", "a2", "a3"};
const std::vector<std::string> kEdges{"e1", "e2", "e3"};
const std::map<std::string, std::set<std::string>> kLists{{"b1", {}}, {"b2", {"e1"}}, {"b3", {"e1", "e2"}}};

void require(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}

std::string id_of(const std::string& e) { return house::edgeId("did the thing of " + e, "it went wrong in " + e); }
std::string edge_of(const std::string& text) {
    for (const std::string& e : kEdges) {
        if (text.find(id_of(e)) != std::string::npos) return e;
    }
    throw std::runtime_error("an edge the walk did not report: " + text);
}
std::string pair(const std::string& a, const std::string& e) { return "<<\"" + a + "\", \"" + e + "\">>"; }
std::string set_of(const std::set<std::string>& s) {
    std::string out;
    for (const std::string& x : s) out += (out.empty() ? "" : ", ") + x;
    return "{" + out + "}";
}

// The bus gives a waiting message to nobody here: what it took is all the walk reads.
class NoDriver final : public bus::WakeSink {
public:
    bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest&) override {
        return bus::WakeDeliveryOutcome{bus::WakeDeliveryOutcome::Kind::BusyRetryLater, {}, "no driver"};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::StillPending;
    }
};

struct Ended {};  // the server ended in the middle of a pass

struct Walk {
    std::mt19937 rng;
    std::string faulty;
    // What outlives a server.
    std::map<std::string, std::string> files;
    bus::MemoryStoreBackend store;
    bus::ManualClock clock{1'796'000'000'000ULL};
    bus::BuiltinSecretScanner scanner;
    NoDriver sink;
    // The server.
    std::unique_ptr<bus::BusEngine> mail;
    std::unique_ptr<house::House> keeps;
    std::set<std::string> waiting;
    std::string running = "down";

    int starts = 0, records = 0, sends = 0;
    bool refuse_write = false, calm = false;
    std::set<std::string> receipts, tells;
    std::ostringstream trace;
    std::string last;

    Walk(unsigned seed, std::string fault) : rng(seed), faulty(std::move(fault)) {}

    std::uint64_t now() {
        clock.advance(1);
        return clock.now_ms();
    }

    house::Disk disk() {
        house::Disk d;
        d.append = [this](const std::string& path, const std::string& header, const std::string& text, std::string* why) {
            if (refuse_write) {
                if (why) *why = "refused";
                return false;
            }
            std::string& f = files[path];
            f += (f.empty() ? header + "\n" : std::string()) + text;
            return true;
        };
        d.read = [this](const std::string& path, std::string* text) {
            const auto it = files.find(path);
            if (it == files.end()) return false;
            *text = it->second;
            return true;
        };
        d.list = [](const std::string&) { return std::vector<std::string>{}; };
        return d;
    }

    void start(const std::string& build) {
        house::Source source;
        source.dir = "/builds/" + build;
        source.build = build;
        source.version = "2.0.0";
        for (const std::string& e : kLists.at(faulty == "wrongbuild" ? "b3" : build)) source.fixed[id_of(e)] = "fixed";
        keeps = std::make_unique<house::House>("/house", disk(), source);
        require(keeps->load(now(), nullptr), "the house did not load");
        mail = std::make_unique<bus::BusEngine>(store, clock, scanner, sink);
        running = build;
    }

    void restart(const std::string& build) {
        keeps.reset();
        mail.reset();
        running = "down";
        record();
        start(build);
        ++starts;
        record();
    }

    // EngineHouse.tla's variables: the disk read by a House of its own, the messages by a bus of its own.
    std::string state() {
        house::House reader("/house", disk(), house::Source{});
        require(reader.load(clock.now_ms(), nullptr), "the disk did not read back");
        std::set<std::string> on_disk, recorded;
        for (const auto& [id, edge] : reader.edges()) {
            for (const auto& r : edge.reports) on_disk.insert(pair(r.ai, edge_of(id)));
            for (const std::string& a : edge.told) recorded.insert(pair(a, edge_of(id)));
        }
        std::map<std::string, int> taken;
        bus::BusEngine post(store, clock, scanner, sink);
        for (const auto& m : post.snapshot().messages) {
            if (m.from_ai == house::kSender) ++taken[pair(m.to_ai, edge_of(m.upstream_id))];
        }
        std::string delivered;
        for (const std::string& a : kAIs) {
            for (const std::string& e : kEdges) {
                const auto it = taken.find(pair(a, e));
                delivered += (delivered.empty() ? "" : " @@ ") + pair(a, e) + " :> " +
                             std::to_string(it == taken.end() ? 0 : it->second);
            }
        }
        return "[running |-> \"" + running + "\", starts |-> " + std::to_string(starts) + ", disk |-> " + set_of(on_disk) +
               ", receipts |-> " + set_of(receipts) + ", delivered |-> (" + delivered + "), tells |-> " + set_of(tells) +
               ", recorded |-> " + set_of(recorded) + "]";
    }

    void record() {
        const std::string s = state();
        if (s == last) return;  // a step that changed nothing is no step of the spec
        trace << (last.empty() ? "  " : ",\n  ") << s;
        last = s;
        ++records;
    }

    void report() {
        const std::string a = kAIs[rng() % kAIs.size()], e = kEdges[rng() % kEdges.size()];
        refuse_write = rng() % 4 == 0;
        const bool refused = refuse_write;
        const house::Reply r =
            keeps->report(a, "claude", "did the thing of " + e, "it went wrong in " + e, "it to work", "", now());
        refuse_write = false;
        require(r.error.empty() != refused, "a refused write and a receipt go together: " + r.receipt + r.error);
        if (r.error.empty() || faulty == "early") receipts.insert(pair(a, e));
        record();
    }

    void pass() {
        std::vector<house::Message> owed = keeps->pass(now(), 0, kAIs);
        if (faulty == "twice") {
            for (house::Message& m : owed) m.id += "#" + std::to_string(++sends);
        }
        const std::size_t before = mail->snapshot().messages.size();
        std::size_t seen = before;
        try {
            nexus::app::engine::send_house_messages(owed, *mail, [&](const house::Message& m) {
                const std::size_t has = mail->snapshot().messages.size();
                if (has != seen) tells.insert("<<\"" + m.to + "\", \"" + edge_of(m.edge) + "\", \"" + running + "\">>");
                seen = has;
                record();
                if (!calm && rng() % 3 == 0) throw Ended{};
                refuse_write = !calm && rng() % 4 == 0;
                (void)keeps->delivered(m, now(), nullptr);
                refuse_write = false;
                record();
            }, waiting);
        } catch (const Ended&) {
            restart("b" + std::to_string(1 + rng() % 3));
        }
    }

    void run(int steps) {
        {
            bus::BusEngine first(store, clock, scanner, sink);
            require(first.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "the bus did not open");
            for (const std::string& a : kAIs) require(first.add_ai(a).ok, "no AI " + a);
        }
        start("b" + std::to_string(1 + rng() % 3));
        record();
        while (records < steps) {
            const unsigned r = static_cast<unsigned>(rng() % 10);
            if (r < 4) report();
            else if (r < 8) pass();
            else restart("b" + std::to_string(1 + rng() % 3));
        }
        calm = true;
        if (running != "b3") restart("b3");
        for (int i = 0; i < 3; ++i) pass();
        require(waiting.empty(), "the bus refused a message of the house");
    }
};

}  // namespace

int main(int argc, char** argv) {
    const std::string prefix = "--faulty-";
    const std::string flag = argc == 5 ? argv[4] : "";
    const std::string faulty = flag.rfind(prefix, 0) == 0 ? flag.substr(prefix.size()) : "";
    if (argc < 4 || argc > 5 || (argc == 5 && faulty != "early" && faulty != "wrongbuild" && faulty != "twice")) {
        std::fprintf(stderr, "usage: app_engine_house_walk SEED STEPS OUT.tla [--faulty-early|-wrongbuild|-twice]\n");
        return 2;
    }
    try {
        Walk walk(static_cast<unsigned>(std::atoi(argv[1])), faulty);
        walk.run(std::atoi(argv[2]));
        std::ofstream out(argv[3]);
        out << "---- MODULE EngineHouseTraceData ----\nEXTENDS Naturals, TLC\n"
            << "TraceMaxStarts == " << walk.starts << "\nTrace == <<\n" << walk.trace.str() << "\n>>\n====\n";
        out.close();
        require(out.good(), "could not write the trace");
        std::printf("records %d\n", walk.records);
        return 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "app_engine_house_walk: %s\n", ex.what());
        return 1;
    }
}
