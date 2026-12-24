// OutsideBus bound to its model: a seeded random walk of the real OutsideBus (app/engine/outside_bus.h), with the real
// bridge, hooks and roster grants inside it, over a fake runner and a fake bus, written as OutsideBusTraceData.tla for
// TLC to check against app/engine/models/OutsideBus.tla through OutsideBusTrace.tla.
//
// The walk plays what is outside the code: the outside bus (which gives the first message it still holds, and may lose
// an acknowledgement), the registry's answers and failures, the AI going away and coming back, the hook's end, the
// worker's steps (a file written or not), and a store that sometimes refuses a commit. After each step it writes what the code did and holds. No time passes but the
// walk's own, no program runs.
//
// --faulty-KIND sets an OutsideFault (away, unasked, released, ackunkept): each walk must then leave the model, which TLC
// reports as a deadlock.
#include "app/bus/tests/walk.h"
#include "app/engine/outside_bus.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::engine;

const char* kind_of(int m) {
    switch (m % 7) {
        case 2: return "sprint";
        case 3: return "stranger";
        case 4: return "bad";
        case 5: return "long";
        case 6: return "nag";
        default: return "ai";
    }
}

std::string id_of(int m) { return std::to_string(m) + "-0"; }
int number_of(const std::string& id) { return id.empty() ? 0 : std::stoi(id.substr(0, id.find('-'))); }

std::string set_lit(const std::set<int>& s) {
    std::string out = "{";
    for (int m : s) out += (out.size() > 1 ? ", " : "") + std::to_string(m);
    return out + "}";
}

class Runner final : public OutsideRunner {
public:
    std::vector<std::string> deliver_words() const override { return {"/bin/deliver"}; }
    Started start_hook(const std::string&, std::uint64_t g, const bus::HookCommand&) override {
        if (hook != "none") broken = "a second hook was started beside the first";
        hook = "run";
        generation = g;
        return {true, {}};
    }
    void release_hook(std::uint64_t g) override {
        if (g == generation && hook == "run") hook = "ending";
    }
    void kill_hook(std::uint64_t) override {}
    void answer(std::uint64_t, std::uint64_t, bool take) override {
        ++answers;
        last = take ? "take" : "withhold";
    }
    void keep(std::uint64_t, std::uint64_t number, bool) override { asked = number; }
    void place(std::uint64_t, std::uint64_t number, const std::string&) override { asked = number; }
    Started start_send(const std::string& key, const bus::NovaBusSend&, const std::string&) override {
        (void)key;
        return {true, {}};
    }
    Started start_query(std::uint64_t t) override {
        ticket = t;
        return {true, {}};
    }
    std::vector<OutsideEvent> take_events() override {
        std::vector<OutsideEvent> out;
        out.swap(events);
        return out;
    }
    std::string mark_problem() const override { return {}; }
    std::string helper_signature() const override { return {}; }
    std::string mark_signature() const override { return {}; }

    std::string hook = "none", last = "none", broken;
    std::uint64_t generation = 0, ticket = 0, asked = 0;
    int answers = 0;
    std::vector<OutsideEvent> events;
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    OutsideFault fault = OutsideFault::None;
    if (args.faulty == "away") fault = OutsideFault::ApplyWhileAway;
    else if (args.faulty == "unasked") fault = OutsideFault::ApplyUnasked;
    else if (args.faulty == "released") fault = OutsideFault::TakeAfterRelease;
    else if (args.faulty == "ackunkept") fault = OutsideFault::AckUnkept;
    else if (!args.faulty.empty()) {
        std::fprintf(stderr, "unknown fault %s\n", args.faulty.c_str());
        return 2;
    }
    walk::Random rnd(args.seed);

    int head = 1;
    bool away = false, store_fails = false, released = false;
    std::set<int> applied, kept, filed, told;
    std::string at = "ok";
    int took = 0, withheld = 0, failures = 0, unkept = 0, placed = 0, wrong = 0;
    std::uint64_t now = 0, deliveries = 0;

    Runner runner;
    bus::MemoryOutboxStore store;
    OutsideBus* self = nullptr;
    OutsideBusHost host;
    host.local_ais = [] { return std::map<std::string, std::string>{{"ada", "codex"}}; };
    host.mail_waits = [&](const std::string&) { return std::string(away ? "stopped" : ""); };
    host.working_dir = [](const std::string&) { return std::string("/made/up"); };
    host.applied = [&](const std::string& key) {
        const int m = number_of(key.substr(key.rfind('#') + 1));
        return applied.count(m) != 0 || told.count(m) != 0;
    };
    host.tell_undeliverable = [&](const bus::BridgeReceiveRequest& req, std::uint64_t, const std::string&) {
        if (store_fails) return bus::Status::Refused("store_failed", "the walk's store refused");
        told.insert(number_of(req.upstream_id.substr(req.upstream_id.rfind('#') + 1)));
        return bus::Status::Ok();
    };
    host.apply = [&](const bus::BridgeReceiveRequest& req) {
        bus::SendReceipt rc;
        const int m = number_of(req.upstream_id.substr(req.upstream_id.rfind('#') + 1));
        if (applied.count(m) != 0) return rc;  // Ok with no message id: a duplicate
        if (std::string(kind_of(m)) == "bad") {
            rc.status = bus::Status::Refused("secret_detected", "made up");
            return rc;
        }
        if (store_fails) {
            rc.status = bus::Status::Refused("store_failed", "the walk's store refused");
            return rc;
        }
        const auto in = self->grants().inspect("ada");
        const bool asked = req.sender_name == "sprint" ||
                           (in.delivery_id == id_of(m) && in.completed >= in.delivery_required);
        at = released || runner.hook != "run" ? "released" : away ? "away" : !asked ? "unasked" : "ok";
        if (at != "ok") ++wrong;
        applied.insert(m);
        rc.message_id = "nx-" + std::to_string(m);
        return rc;
    };
    host.tell = [](const std::string&, const std::string&, const std::string&) { return bus::Status::Ok(); };
    OutsideBus outside(store, runner, host, OutsideNames::Bare);
    self = &outside;
    outside.set_fault_for_test(fault);
    outside.start(now);

    std::vector<std::string> records;
    const auto record = [&] {
        const auto in = outside.grants().inspect("ada");
        const auto view = outside.hooks().view("ada");
        records.push_back(
            "[hook |-> \"" + runner.hook + "\", refused |-> " +
            walk::boolean(runner.hook != "none" && view && view->refused) + ", wire |-> " +
            std::to_string(number_of(outside.waiting("ada"))) + ", step |-> \"" + outside.waits_for("ada") +
            "\", head |-> " + std::to_string(head) + ", away |-> " + walk::boolean(away) + ", addr |-> " +
            walk::boolean(outside.grants().addresses().count("ada") != 0) + ", started |-> " +
            std::to_string(in.started) + ", done |-> " + std::to_string(in.completed) + ", fl |-> " +
            walk::boolean(in.in_flight != 0) + ", dId |-> " + std::to_string(number_of(in.delivery_id)) +
            ", dReq |-> " + std::to_string(in.delivery_required) + ", applied |-> " + set_lit(applied) +
            ", kept |-> " + set_lit(kept) + ", filed |-> " + set_lit(filed) + ", told |-> " + set_lit(told) +
            ", last |-> \"" + runner.last + "\", at |-> \"" + at + "\", release |-> " + walk::boolean(released) + "]");
    };
    // What the outside bus does with the answer the code gave, if it gave one.
    const auto settle = [&](int before) {
        if (runner.answers == before) return;
        if (runner.last == "withhold") {
            ++withheld;
            return;
        }
        ++took;
        if (rnd.below(4) != 0) ++head;
    };

    record();
    // The server ends in the walk's last steps (case 5).
    while (static_cast<int>(records.size()) <= args.steps) {
        const auto in = outside.grants().inspect("ada");
        const int before = runner.answers;
        store_fails = rnd.below(6) == 0;
        unsigned pick = rnd.below(released ? 6 : 17);
        // A delivery of a hook asked to go is applied at once only if it needs no roster: the fault's walk brings one about.
        const bool bring = fault == OutsideFault::TakeAfterRelease && !released && std::string(kind_of(head)) == "sprint" &&
                           outside.waiting("ada").empty();
        if (bring && runner.hook == "ending") pick = 0;
        if (bring && runner.hook == "run" && in.in_flight != 0) pick = 1;
        switch (pick) {
            case 0: case 6: case 7: case 8: case 9: {  // Offer, OfferLate
                const auto view = outside.hooks().view("ada");
                const bool told = view && view->refused;
                if (runner.hook == "none" || told || !outside.waiting("ada").empty()) continue;
                OutsideEvent ev;
                ev.kind = OutsideEvent::Kind::Delivery;
                ev.inbox = "ada";
                ev.generation = runner.generation;
                ev.number = ++deliveries;
                const std::string kind = kind_of(head);
                bus::HookDelivery d;
                d.id = id_of(head);
                d.from = kind == "nag" || kind == "sprint" ? "sprint" : kind == "stranger" ? "stranger" : "peer";
                d.subject = kind == "nag" ? "NUDGE" : "hello";
                ev.in_file = kind == "long";
                if (!ev.in_file) d.body = "text";
                ev.delivery = std::make_shared<const bus::HookDelivery>(std::move(d));
                ev.kept = kept.count(head) != 0;
                runner.events.push_back(ev);
                (void)outside.pump(now);
                settle(before);
                break;
            }
            case 1: {  // QueryAnswers, QueryFails
                if (in.in_flight == 0) continue;
                OutsideEvent ev;
                ev.kind = OutsideEvent::Kind::QueryEnded;
                ev.number = in.in_flight;
                ev.query.launched = true;
                ev.query.exit_code = bring || rnd.below(5) == 0 ? 1 : 0;
                if (ev.query.exit_code != 0) ++failures;
                ev.query.out = "nexus-bus-roster-v1\nada\tcodex\t127.0.0.1:6379\npeer\tclaude\t\n";
                runner.events.push_back(ev);
                (void)outside.pump(now);
                settle(before);
                break;
            }
            case 2: {  // HookEnds
                // One that serves on ends now and then; one told no, or asked to go, ends soon.
                if (runner.hook == "none") continue;
                const auto view = outside.hooks().view("ada");
                if (runner.hook == "run" && !(view && view->refused) && rnd.below(5) != 0) continue;
                OutsideEvent ev;
                ev.kind = OutsideEvent::Kind::HookEnded;
                ev.inbox = "ada";
                ev.generation = runner.generation;
                runner.hook = "none";
                runner.events.push_back(ev);
                (void)outside.pump(now);
                break;
            }
            case 3:  // Goes: here more than away
                if (!away && rnd.below(3) != 0) continue;
                away = !away;
                break;
            case 4: case 14: case 15: case 16: {  // StepEnds: the worker wrote the file, or could not
                const std::string step = outside.waits_for("ada");
                if (step != "kept" && step != "refused" && step != "placed") continue;
                OutsideEvent ev;
                ev.kind = OutsideEvent::Kind::StepDone;
                ev.inbox = "ada";
                ev.generation = runner.generation;
                ev.number = runner.asked;
                ev.ok = rnd.below(4) != 0 && !(fault == OutsideFault::AckUnkept && step == "kept");
                ev.text = ev.ok ? "incoming/made-up" : "no room";
                if (!ev.ok && (step == "kept" || fault == OutsideFault::None)) ++unkept;
                if (ev.ok && step == "kept") kept.insert(head);
                if (ev.ok && step == "refused") filed.insert(head);
                if (ev.ok && step == "placed") ++placed;
                runner.events.push_back(ev);
                (void)outside.pump(now);
                settle(before);
                break;
            }
            case 5:  // Release
                if (released || static_cast<int>(records.size()) <= args.steps - 30) continue;
                released = true;
                outside.release(now);
                break;
            default:  // Tick: past every wait of the code's
                now += 31000;
                outside.tick(now);
                break;
        }
        if (!runner.broken.empty()) {
            std::fprintf(stderr, "%s\n", runner.broken.c_str());
            return 1;
        }
        record();
    }
    // Every kind of answer and step was met, so the trace exercises each path of the code; a faulty walk did its fault.
    if (args.faulty.empty() ? (took == 0 || kept.empty() || told.empty() || placed == 0 || unkept == 0 || withheld == 0 ||
                               failures == 0 || !released)
                            : (fault == OutsideFault::AckUnkept ? unkept == 0 : wrong == 0)) {
        std::fprintf(stderr, "the walk missed a step kind: took %d kept %zu told %zu placed %d unkept %d withheld %d "
                             "failures %d wrong %d\n",
                     took, kept.size(), told.size(), placed, unkept, withheld, failures, wrong);
        return 1;
    }
    return walk::write(args.out, "OutsideBusTraceData", records, "TraceMax == 1000000\n") ? 0 : 1;
}
