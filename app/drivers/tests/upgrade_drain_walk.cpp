// Seeded trace walk of an upgrade's drain (swap row 3.10): the real DriverSessionManager and UpgradeDrain
// (app/drivers/upgrade_drain.h) over an in-memory store and a fake process host, two sessions on the Mock harness.
// Each step is a prompt, a turn's end (with or without a background agent left running), an agent's end, a tick of the
// clock, or an ask of the drain; the code's own state is recorded after each, and TLC checks the trace against
// models/AppUpgradeDrain.tla through models/AppUpgradeDrainTrace.tla.
//
// Usage: app_drivers_upgrade_drain_walk SEED STEPS OUT.tla [--faulty-KIND]
//   KIND: waitsonidle, nodeadline, stopsbusy, marksdown, stopsearly (UpgradeDrainFaults); the un-faulted model must refuse each.
//
// The seam: the fake host (which driver a line goes to, a stop's exit) and the clock are the walk's.
#include "upgrade_drain.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

constexpr std::uint64_t kTickMs = 1000;
constexpr std::uint64_t kMaxTime = 4;
constexpr std::uint64_t kLimit = 2;
const char* const kSessions[] = {"s1", "s2"};

// One fake driver per session, found by the session's directory in the launch's cwd.
class SeatHost final : public ProcessHost {
public:
    class Handle final : public ProcessHandle {
    public:
        Handle(SeatHost& host, std::string seat, std::int64_t pid) : host_(host), seat_(std::move(seat)), pid_(pid) {}
        ~Handle() override {
            auto it = host_.handles_.find(seat_);
            if (it != host_.handles_.end() && it->second == this) host_.handles_.erase(it);
        }
        Status write_line(std::string_view) override {
            return exited ? Status::failed("fake driver exited") : Status::ok();
        }
        Status close_stdin() override { return Status::ok(); }
        Status read_lines(int, std::vector<std::string>& out, bool& eof) override {
            out.assign(lines.begin(), lines.end());
            lines.clear();
            eof = exited;
            return Status::ok();
        }
        ProcessExit poll_exit() override { return ProcessExit{exited, exited ? std::optional<int>(0) : std::nullopt, {}}; }
        Status terminate(bool) override {
            exited = true;
            return Status::ok();
        }
        std::int64_t pid() const override { return pid_; }
        std::deque<std::string> lines;
        bool exited = false;

    private:
        SeatHost& host_;
        std::string seat_;
        std::int64_t pid_;
    };

    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>&, std::unique_ptr<ProcessHandle>& out) override {
        std::string seat;
        for (const char* s : kSessions) {
            if (spec.cwd.find(std::string("/") + s + "/") != std::string::npos) seat = s;
        }
        if (seat.empty()) return Status::refused("fake host: no session in cwd " + spec.cwd);
        auto h = std::make_unique<Handle>(*this, seat, next_pid_++);
        handles_[seat] = h.get();
        out = std::move(h);
        return Status::ok();
    }
    void say(const std::string& seat, std::string line) {
        auto it = handles_.find(seat);
        if (it != handles_.end()) it->second->lines.push_back(std::move(line));
    }

private:
    std::map<std::string, Handle*> handles_;
    std::int64_t next_pid_ = 7001;
};

std::string done_line(std::uint64_t turn) {
    proto::Done d;
    d.turn = turn;
    d.outcome = proto::Outcome::Ok;
    return proto::encode_driver_message(d);
}

std::string agents_line(std::uint32_t count) {
    proto::ChildAgents ca;
    ca.count = count;
    ca.wake_required = false;
    for (std::uint32_t i = 0; i < count; ++i) ca.labels.push_back("agent-" + std::to_string(i + 1));
    return proto::encode_driver_message(ca);
}

const char* work_of(const SessionSnapshot& s) {
    if (s.open_turn != 0) return "turn";
    if (s.child_count > 0) return "agent";
    return "none";
}

struct Record {
    std::string op;
    std::string s;
    std::map<std::string, bool> alive, live, down;
    std::map<std::string, std::string> work;
    std::map<std::string, int> owed;
    std::uint64_t deadline = 0;
    std::string verdict;
};

std::string tb(bool b) { return b ? "TRUE" : "FALSE"; }

template <class V, class F>
std::string fn(const std::map<std::string, V>& m, F&& show) {
    std::string out = "(";
    bool first = true;
    for (const auto& [k, v] : m) {
        if (!first) out += " @@ ";
        first = false;
        out += "\"" + k + "\" :> " + show(v);
    }
    return out + ")";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s SEED STEPS OUT.tla [--faulty-KIND]\n", argv[0]);
        return 2;
    }
    std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::uint64_t steps = std::strtoull(argv[2], nullptr, 10);
    const std::string out_path = argv[3];
    UpgradeDrainFaults faults;
    std::string faulty;
    if (argc >= 5) {
        if (std::strncmp(argv[4], "--faulty-", 9) != 0) {
            std::fprintf(stderr, "upgrade_drain_walk: unknown argument %s\n", argv[4]);
            return 2;
        }
        faulty = argv[4] + 9;
        if (faulty == "waitsonidle") faults.waits_on_idle = true;
        else if (faulty == "nodeadline") faults.no_deadline = true;
        else if (faulty == "stopsbusy") faults.stops_busy = true;
        else if (faulty == "marksdown") faults.marks_down = true;
        else if (faulty == "stopsearly") faults.stops_early = true;
        else {
            std::fprintf(stderr, "upgrade_drain_walk: unknown fault %s\n", faulty.c_str());
            return 2;
        }
    }
    auto next_rand = [&seed]() -> std::uint32_t {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<std::uint32_t>((seed >> 32) & 0xFFFFFFFFu);
    };

    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    if (!st::Store::open(fs, "upgrade-drain-walk", st::OpenOptions{}, store).is_ok()) return 1;
    SeatHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    if (!DriverSessionManager::open(*store, host, "srv-guid-upgrade-walk", "/srv", mgr).is_ok()) return 1;
    // Both AIs are admin, so the shipped library starts their Mock drivers unwalled; the wall is not this walk's.
    mgr->set_admin_authority([](const std::string&) { return true; });
    mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                             std::vector<int>&) { return Status::ok(); });
    const char* const names[] = {"ann", "bob"};
    for (int i = 0; i < 2; ++i) {
        SessionConfig cfg;
        cfg.session_id = kSessions[i];
        cfg.ai_name = names[i];
        cfg.harness = Harness::Mock;
        cfg.account = "acct-walk";
        cfg.binary = "/bin/mock-cli";
        cfg.account_home = std::string("/srv/") + kSessions[i] + "/home";
        cfg.project_dir = std::string("/srv/") + kSessions[i] + "/proj";
        if (!mgr->create_or_update_session(cfg).is_ok()) return 1;
    }

    UpgradeDrain drain(kLimit * kTickMs, faults);
    std::uint64_t clock = 0;
    std::string verdict = "none";
    std::vector<Record> trace;
    auto record = [&](std::string op, std::string s) {
        Record r;
        r.op = std::move(op);
        r.s = std::move(s);
        for (const char* id : kSessions) {
            const SessionSnapshot* snap = mgr->session(id);
            r.alive[id] = snap->driver_alive;
            r.live[id] = snap->durable_live;
            r.down[id] = snap->driver_down;
            r.work[id] = work_of(*snap);
            r.owed[id] = snap->return_owed != 0 ? 1 : 0;
        }
        r.deadline = drain.deadline_ms() / kTickMs;
        r.verdict = verdict;
        trace.push_back(std::move(r));
    };

    auto ask = [&](std::uint64_t now) {
        const auto answer = drain.ask(*mgr, now);
        switch (answer.verdict) {
            case UpgradeDrain::Verdict::hand_over: verdict = "handover"; break;
            case UpgradeDrain::Verdict::wait: verdict = "wait"; break;
            case UpgradeDrain::Verdict::withdrawn: verdict = "withdrawn"; break;
        }
        record("ask", "");
        return answer.verdict == UpgradeDrain::Verdict::hand_over;
    };
    auto any_work = [&] {
        for (const char* id : kSessions) {
            if (!mgr->upgrade_work(id).empty()) return true;
        }
        return false;
    };

    // The body: until STEPS records, a drain is asked (after the first third) only while some session holds work, so it
    // waits or is withdrawn and the walk goes on; idle drivers beside the work run on and take prompts.
    bool handed = false;
    for (std::uint64_t n = 0; n < steps * 8 && trace.size() < steps && !handed; ++n) {
        const std::uint32_t roll = next_rand() % 100;
        const std::string s = kSessions[next_rand() % 2];
        const SessionSnapshot* snap = mgr->session(s);
        const std::uint64_t now = clock * kTickMs;
        if (roll < 30) {
            if (snap->open_turn != 0 || snap->child_count > 0 || snap->driver_down) continue;
            if (!mgr->submit_prompt(s, "walk prompt", nullptr, false).is_ok()) return 1;
            record("prompt", s);
        } else if (roll < 50) {
            if (snap->open_turn == 0) continue;
            const bool agent = (next_rand() % 3) == 0;
            if (agent) host.say(s, agents_line(1));
            host.say(s, done_line(snap->open_turn));
            if (!mgr->poll_session(s, 0, now).is_ok()) return 1;
            record(agent ? "endagent" : "end", s);
        } else if (roll < 60) {
            if (snap->open_turn != 0 || snap->child_count == 0) continue;
            host.say(s, agents_line(0));
            if (!mgr->poll_session(s, 0, now).is_ok()) return 1;
            record("agentend", s);
        } else if (roll < 75) {
            // The clock runs once the drain may be asked, so its deadline comes within the walk.
            if (clock >= kMaxTime || trace.size() < steps / 3) continue;
            ++clock;
            record("tick", "");
        } else {
            if (trace.size() < steps / 3 || !any_work()) continue;
            handed = ask(now);
        }
    }
    // The close: every turn and agent ends, then the drain is asked at the quiet point and hands over.
    for (const char* id : kSessions) {
        if (handed) break;
        const SessionSnapshot* snap = mgr->session(id);
        const std::uint64_t now = clock * kTickMs;
        if (snap->open_turn != 0) {
            host.say(id, done_line(snap->open_turn));
            if (!mgr->poll_session(id, 0, now).is_ok()) return 1;
            record("end", id);
        }
        if (snap->child_count > 0) {
            host.say(id, agents_line(0));
            if (!mgr->poll_session(id, 0, now).is_ok()) return 1;
            record("agentend", id);
        }
    }
    if (!handed) (void)ask(clock * kTickMs);

    std::ofstream f(out_path);
    f << "------------------------ MODULE AppUpgradeDrainTraceData ------------------------\n"
         "\\* Written by app/drivers/tests/upgrade_drain_walk.cpp: a trace of the C++ upgrade drain, for\n"
         "\\* AppUpgradeDrainTrace.tla.\n"
         "EXTENDS TLC\n";
    f << "TraceSessions == {\"s1\", \"s2\"}\nTraceMaxTime == " << kMaxTime << "\nTraceLimit == " << kLimit
      << "\nTrace == <<\n";
    std::map<std::string, int> kinds;
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const Record& r = trace[i];
        f << "    [op |-> \"" << r.op << "\", s |-> \"" << r.s << "\", alive |-> " << fn(r.alive, tb)
          << ", work |-> " << fn(r.work, [](const std::string& w) { return "\"" + w + "\""; })
          << ", live |-> " << fn(r.live, tb) << ", down |-> " << fn(r.down, tb)
          << ", owed |-> " << fn(r.owed, [](int v) { return std::to_string(v); }) << ", deadline |-> " << r.deadline
          << ", verdict |-> \"" << r.verdict << "\"]" << (i + 1 < trace.size() ? ",\n" : "\n");
        ++kinds[r.op == "ask" ? "ask-" + r.verdict : r.op];
    }
    f << ">>\n=============================================================================\n";
    f.close();
    std::printf("{\"faulty\": \"%s\", \"records\": %zu, \"steps\": {", faulty.c_str(), trace.size());
    bool first = true;
    for (const auto& [k, v] : kinds) {
        std::printf("%s\"%s\": %d", first ? "" : ", ", k.c_str(), v);
        first = false;
    }
    std::printf("}}\nrecords %zu\n", trace.size());
    return trace.empty() ? 1 : 0;
}
