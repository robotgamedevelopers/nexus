// Record the real Hub's bus admissions on a batched DurableStore. The disk projection
// reopens a copy of MemFs after dropping every unsynced write.
#include "server/bus_attachment.h"
#include "server/durable.h"
#include "server/pass.h"

#include <algorithm>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <vector>

void writePeerTrace(std::ostream&, nexus::sync::Hub&, const nexus::server::DurableStore&, bool faultyCache);

namespace {
using namespace nexus;
using namespace nexus::sync;
using server::DurableStore;

constexpr auto messageId = "1000-0";
constexpr const char* inboxes[] = {"ada", "bo"};

// Each inbox's own stream on the bus's Redis, as BusInbox reads it: its receipt is (lane, id) (sync::BusLane).
BusLane laneOf(const std::string& inbox) {
    return server::busLane("127.0.0.1:6379", inbox, server::busInboxStream(inbox, false));
}

class Driver final : public Responder {
public:
    SessionInfo defaults(const std::string& name) const override { return {name, "driver", {}, {}, {}}; }
    std::vector<SessionChange> prepareBus(SessionId, const std::string&, std::string&) override { return {}; }
    std::vector<SessionChange> send(SessionId, const std::string&) override { throw std::logic_error("human send"); }
    std::vector<SessionChange> queue(SessionId, const std::string&) override { throw std::logic_error("human queue"); }
    std::vector<SessionChange> stop(SessionId) override { return {}; }
    void sent(SessionId, bool) override {}
    void configured(SessionId, const SessionInfo&) override {}
};

std::string projection(const DurableStore& store) {
    std::string result = "<<";
    for (const auto* name : inboxes) {
        std::size_t visible = 0;
        for (const auto id : store.ids()) {
            const auto* session = store.find(id);
            if (session->info.aiName == name)
                visible += std::count_if(session->transcript.begin(), session->transcript.end(),
                    [](const EntryRef& entry) { return entry->kind == EntryKind::Bus; });
        }
        if (result.size() > 2) result += ", ";
        const auto receipt = store.applied(busReceiptKey(name, laneOf(name), messageId));
        result += "<<" + std::to_string(receipt) + ", " + std::to_string(visible) + ">>";
    }
    return result + ">>";
}

void writeTrace(std::ostream& out, server::PassOrder::Fault fault) {
    store::MemFs fs;
    Driver driver;
    std::unique_ptr<DurableStore> store;
    std::unique_ptr<Hub> hub;
    std::string why;
    auto open = [&] {
        store = std::make_unique<DurableStore>();
        if (!store->open(fs, "store", &why)) throw std::runtime_error(why);
        hub = std::make_unique<Hub>(*store, Limits{}, &driver);
        accounts::Registry registry;
        for (const auto* name : inboxes) registry.ais.push_back({name, {}, {}, {}});
        hub->useAccounts(registry, nullptr);
    };
    open();
    out << "---- MODULE BusDeliveryData ----\nTrace == <<\n";
    auto record = [&](const char* op, const std::string& inbox = {}) {
        store::MemFs crashed(fs);
        crashed.crash(crashed.plan_all(false));
        DurableStore disk;
        if (!disk.open(crashed, "store", &why)) throw std::runtime_error(why);
        if (std::string_view(op) != "init") out << ",\n";
        out << "[op |-> \"" << op << "\", inbox |-> \"" << inbox << "\", mem |-> " << projection(*store)
            << ", disk |-> " << projection(disk) << "]";
    };
    auto restart = [&] {
        hub.reset();
        store.reset();
        fs.crash(fs.plan_all(false));
        open();
        record("restart");
    };

    // One pass of the server's loop, in the order the real PassOrder gives (server/pass.h, the order Server::run takes
    // through take_pass_step): Hold begins the batch, Apply admits the pass's messages (or clears ada's bubble), Flush
    // is the batch's one sync, and Release acknowledges every message the pass admitted, as Server::release does
    // through BusListeners::flushed. The walk plays the hooks' awaiting-flush (the seam: no hook process runs).
    // crashBefore names the step the server dies before (Flush or Release), or Done for none.
    struct Pass final : server::PassSteps {
        std::function<void()> hold_, apply_, flush_, release_;
        void tick() override {}
        server::PassOrder::Outcome wait(std::string*) override { return server::PassOrder::Outcome::Ok; }
        server::PassOrder::Outcome hold(bool, std::string*) override {
            hold_();
            return server::PassOrder::Outcome::Ok;
        }
        server::PassOrder::Outcome apply(std::string*) override {
            apply_();
            return server::PassOrder::Outcome::Changed;
        }
        server::PassOrder::Outcome flush(std::string*) override {
            flush_();
            return server::PassOrder::Outcome::Ok;
        }
        void release() override { release_(); }
        void state() override {}
    };
    auto pass = [&](const std::vector<std::string>& admit, bool clear, server::PassOrder::Step crashBefore) {
        std::vector<std::string> awaiting;
        Pass steps;
        steps.hold_ = [&] { store->beginBatch(); };
        steps.apply_ = [&] {
            if (clear) {
                SessionChange change{};
                change.clearTranscript = true;
                const auto* session = hub->state().first("ada");
                if (!session || !store->commit(session->id, {change}, {}, 0, &why)) throw std::runtime_error(why);
                record("clear", "ada");
            }
            for (const auto& inbox : admit) {
                if (!hub->receiveBus(inbox, laneOf(inbox), messageId, "sender", "hello", "hello", &why))
                    throw std::runtime_error(why);
                awaiting.push_back(inbox);
                record("receive", inbox);
            }
        };
        steps.flush_ = [&] {
            if (!store->flush(&why)) throw std::runtime_error(why);
            record("flush");
        };
        steps.release_ = [&] {
            for (const auto& inbox : awaiting) record("reply", inbox);
            awaiting.clear();
        };
        server::PassOrder order(fault);
        for (;;) {
            const auto next = order.next();
            if (next == server::PassOrder::Step::Done) return;
            if (next == crashBefore) {
                restart();    // the hooks' connections die with the server: nothing more is acknowledged
                return;
            }
            server::take_pass_step(order, steps, &why);
        }
    };
    using Step = server::PassOrder::Step;

    record("init");
    pass({"ada"}, false, Step::Flush);      // admission did not reach disk
    pass({"ada"}, false, Step::Release);    // admission reached disk, reply lost
    pass({"ada"}, false, Step::Done);       // the replay: seen, acknowledged after its flush
    restart();
    pass({}, true, Step::Done);             // ada's bubble cleared
    pass({"ada", "bo"}, false, Step::Done); // ada's bubble was cleared, its receipt retained; bo: the same ID
    restart();
    out << "\n>>\n====\n";
}
} // namespace

//   bus_delivery_trace [--faulty-release-before-flush] <out.tla>     BusDeliveryData
//   bus_delivery_trace --peer-roster [--faulty-cache] <out.tla>     BusPeerFilterData
// The faults show the binding can fail: the pass acknowledges before its flush (PassOrder::Fault::ReleaseBeforeFlush:
// AckOnlyDurable); a sender the registry once named taken as an AI with no read begun after the offer
// (DecisionMatchesEvidence).
int main(int argc, char** argv) {
    if (argc < 2 || argc > 4) return 2;
    const bool peer = std::string_view(argv[1]) == "--peer-roster";
    const int flags = argc - 2 - (peer ? 1 : 0);
    const std::string_view flag = flags == 1 ? std::string_view(argv[argc - 2]) : std::string_view();
    if (flags < 0 || flags > 1) return 2;
    if (flags == 1 && flag != (peer ? "--faulty-cache" : "--faulty-release-before-flush")) return 2;
    try {
        std::ofstream out(argv[argc - 1]);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        if (peer) {
            store::MemFs fs;
            DurableStore store;
            std::string why;
            if (!store.open(fs, "store", &why)) throw std::runtime_error(why);
            Driver driver;
            Hub hub(store, Limits{}, &driver);
            accounts::Registry roster;
            roster.ais.push_back({"ada", {}, {}, {}});
            hub.useAccounts(roster, nullptr);
            writePeerTrace(out, hub, store, flags == 1);
        } else {
            writeTrace(out, flags == 1 ? server::PassOrder::Fault::ReleaseBeforeFlush : server::PassOrder::Fault::None);
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
