// Drive the real Hub, durable store, supervisor and swap codec with a fake host and two injected clocks.
// The trace observes the committed transcript rather than predicting release from the clock.
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "drivers_swap_rig.h"

namespace {
using namespace nexus;
using namespace nexus::server;

struct Episode {
    store::MemFs fs;
    swap_rig::FakeHost host;
    swap_rig::Image image;
    std::uint64_t num = 0;
    sync::SessionId id = 0;
    Millis now = swap_rig::kNow;
    Millis wall = 1796090000000ull;
    unsigned typed = 0;
    std::string why;

    bool open(const std::vector<SwapSession>* sessions = nullptr) {
        image.clockFn = [this] { return now; };
        image.wallFn = [this] { return wall; };
        if (!image.open(fs, host, sessions, &why)) return false;
        image.hub->goalsWith(image.wallFn);
        return true;
    }

    bool apply(sync::ActionKind kind, const std::string& text = {}) {
        sync::Action a;
        a.num = ++num;
        a.kind = kind;
        a.session = id;
        a.text = text;
        if (kind == sync::ActionKind::Ensure) a.aiName = "ada";
        return image.hub->apply(a, &why, "window");
    }

    // A prompt entry alone does not prove delivery. Answer a real driver start
    // through the fake pipes, and finish the turn so the next crash exercises
    // durable report recovery without introducing an interrupted-turn retry.
    bool serve() {
        bool changed = false;
        if (!image.drivers->serve(now, &changed)) return false;
        const auto* sup = image.drivers->supervisor(id);
        if (!sup || sup->phase() != Phase::Starting) return true;
        auto* proc = host.find(image.drivers->pid(id));
        if (!proc) return false;
        proc->out += driver::encode(driver::Hello{1, image.harness, {"limit"}}).line;
        proc->out += driver::encode(driver::Credential{driver::Billing::Subscription, "max"}).line;
        if (!image.drivers->serve(now, &changed)) return false;
        sup = image.drivers->supervisor(id);
        if (!sup || sup->state().openTurn == 0) return true;
        const auto turn = sup->state().openTurn;
        proc->out += driver::encode(driver::Text{turn, "done"}).line;
        proc->out += driver::encode(driver::Done{turn, driver::Outcome::Ok, {}, {}}).line;
        return image.drivers->serve(now, &changed);
    }

    bool step(std::string_view op, bool skip) {
        if (op == "reset") {
            if (!open() || !apply(sync::ActionKind::Ensure) || image.store->ids().size() != 1) return false;
            id = image.store->ids().front();
        } else if (op == "swap") {
            if (!image.drivers->swappable(&why) || image.drivers->busy()) return false;
            SwapRecord before, after;
            before.from = std::string(64, 'a');
            before.binary = "/s/builds/a/bin/nexus-server";
            before.storeLock = 3;
            before.dir = 4;
            before.sessions = image.drivers->swapSessions();
            if (!decodeSwapRecord(encodeSwapRecord(before), &after, &why)) return false;
            image.vanish(host);
            if (!open(&after.sessions)) return false;
        } else if (op == "crash") {
            image.vanish(host);
            fs.crash(fs.plan_all(false));
            now = swap_rig::kNow;
            if (!open()) return false;
        } else if (op == "tick") {
            now += 60000;
            wall += 60000;
        } else if (op == "stop") {
            if (!skip && !apply(sync::ActionKind::Stop)) return false;
        } else if (!apply(sync::ActionKind::Send, op == "arm" ? "/heads-down 2" :
                  op == "off" ? "/heads-down off" : std::to_string(++typed))) return false;
        return serve();
    }

    bool observe(std::ostream& trace) const {
        const auto* stored = image.store->find(id);
        if (!stored) return false;
        unsigned reports = 0;
        std::string_view prompt;
        bool ordered = true;
        for (const auto& e : stored->transcript) {
            if (e->answer && e->text.starts_with("Heads-down ended.")) ++reports;
            if (e->kind == EntryKind::Person) {
                if (!reports) ordered = false;
                prompt = prompt.empty() ? std::string_view(e->text) : "split";
            }
        }
        // FakeHost keeps the decoded messages across image changes. Observe both
        // sides of the release, including duplicate sends after a restart.
        unsigned sends = 0;
        std::string_view released;
        for (const auto& event : host.events) {
            if (!event.starts_with("send ")) continue;
            ++sends;
            const auto split = event.find(' ', 5);
            if (split == std::string::npos || std::string_view(event).substr(split + 1) != prompt ||
                sends != 1) released = "99";
            else if (prompt == "1\n\n2") released = "1,2";
            else if (prompt == "1") released = "1";
            else released = "99";
        }
        if (!prompt.empty() && !sends) released = "99";
        trace << "[armed |-> " << (image.drivers->headsDown(id) ? "TRUE" : "FALSE")
              << ", stopped |-> " << (image.hub->stopped("ada") ? "TRUE" : "FALSE") << ", queue |-> <<";
        for (std::size_t i = 0; i < stored->queue.size(); ++i) {
            const auto& q = stored->queue[i];
            trace << (i ? "," : "") << (q == "1" || q == "2" ? q : "99");
        }
        trace << ">>, released |-> <<" << released << ">>, reports |-> " << reports
              << ", ordered |-> " << (ordered ? "TRUE" : "FALSE") << "]";
        return true;
    }
};
}

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5 || (argc == 5 && std::string_view(argv[4]) != "--faulty-skip-stop")) return 2;
    const std::vector<std::string_view> actions = {
        "reset","stop","arm","enqueue","tick","swap","enqueue","crash","tick","crash",
        "reset","arm","enqueue","enqueue","off","crash",
        "reset","arm","enqueue","stop","tick","tick",
        "reset","stop","arm","off"};
    if (std::strtoul(argv[2], nullptr, 10) != actions.size()) return 2;
    std::ofstream trace(argv[3]);
    trace << "---- MODULE HeadsDownTraceData ----\nTrace == <<\n";
    std::unique_ptr<Episode> episode;
    for (std::size_t i = 0; i < actions.size(); ++i) {
        const auto op = actions[i];
        if (op == "reset") episode = std::make_unique<Episode>();
        if (i) trace << ",\n";
        trace << "[action |-> \"" << op << "\", seen |-> ";
        if (!episode->step(op, argc == 5 && i == 19) || !episode->observe(trace)) {
            std::cerr << "heads_down_walk step " << i+1 << " " << op << ": " << episode->why << "\n";
            return 1;
        }
        trace << "]";
    }
    trace << "\n>>\n====\n";
    return trace ? 0 : 1;
}
