// The sign-in walk (roadmap row 2.5): a seeded random walk over the real DriverSessionManager that records, after
// every step, what the code holds, as AppDriversSignInTraceData for models/AppDriversSignInTrace.tla, which checks it
// is a behaviour of models/AppDriversSignIn.tla. Three Mock sessions of three AIs: s1 and s2 on account "a", s3 on
// "b". Steps: the person's prompt, the person's
// /restart with a prompt after it, another AI's message, a wake, a driver's NoCredential, a turn's Done, a clock tick
// (2.5 s; the timed check then runs at each session's poll), and the login landing for a signed-out account. A
// refused prompt is a step too. No real time: the clock is a number the walk keeps.
//
//   sign_in_walk SEED STEPS OUT.tla [--faulty-outputlifts]
//
// --faulty-outputlifts: a turn's Done on a session whose account is out also signs the account in (the audit's M17:
// output lifting the hold), recorded as a plain Done. The model must refuse that trace.
#include "sessions.h"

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

// The mock host, with a line said to one driver (the plain mock says it to all).
class Router final : public ProcessHost {
public:
    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                 std::unique_ptr<ProcessHandle>& out) override {
        std::unique_ptr<ProcessHandle> h;
        Status s = inner_.spawn(spec, preserve_fds, h);
        if (s.is_ok()) out = std::make_unique<Handle>(*this, std::move(h));
        return s;
    }
    void say(std::int64_t pid, std::string line) { pending_[pid].push_back(std::move(line)); }
    std::size_t go_ons = 0;  // v1's go-on written to any driver

private:
    class Handle final : public ProcessHandle {
    public:
        Handle(Router& r, std::unique_ptr<ProcessHandle> h) : r_(r), h_(std::move(h)) {}
        Status write_line(std::string_view line) override {
            if (line.find("The session was interrupted. Please continue") != std::string_view::npos) ++r_.go_ons;
            return h_->write_line(line);
        }
        Status close_stdin() override { return h_->close_stdin(); }
        Status read_lines(int t, std::vector<std::string>& lines, bool& eof) override {
            Status s = h_->read_lines(t, lines, eof);
            auto& q = r_.pending_[h_->pid()];
            while (!q.empty()) {
                lines.push_back(std::move(q.front()));
                q.pop_front();
            }
            return s;
        }
        ProcessExit poll_exit() override { return h_->poll_exit(); }
        Status terminate(bool force) override { return h_->terminate(force); }
        std::int64_t pid() const override { return h_->pid(); }

    private:
        Router& r_;
        std::unique_ptr<ProcessHandle> h_;
    };
    MockProcessHost inner_;
    std::map<std::int64_t, std::deque<std::string>> pending_;
};

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                         std::vector<int>&) {
    return Status::ok();
}

const char* const kSessions[] = {"s1", "s2", "s3"};
const char* account_of(const std::string& s) { return s == "s3" ? "b" : "a"; }

struct Record {
    std::string op;
    std::string s = "s1";
    std::string a = "a";
    std::uint64_t clock = 0;
    bool held[3] = {false, false, false};
    bool open[3] = {false, false, false};
    std::size_t queue[3] = {0, 0, 0};
    bool out_a = false;
    bool out_b = false;
};

const char* tbool(bool b) { return b ? "TRUE" : "FALSE"; }

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "Usage: %s SEED STEPS OUT.tla [--faulty-outputlifts]\n", argv[0]);
        return 2;
    }
    std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::uint64_t min_steps = std::strtoull(argv[2], nullptr, 10);
    const std::string out_path = argv[3];
    std::string faulty;
    if (argc >= 5 && std::strncmp(argv[4], "--faulty-", 9) == 0) faulty = argv[4] + 9;
    if (!faulty.empty() && faulty != "outputlifts") {
        std::fprintf(stderr, "sign_in_walk: unknown fault %s\n", faulty.c_str());
        return 2;
    }
    auto next_rand = [&seed]() -> std::uint32_t {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<std::uint32_t>((seed >> 32) & 0xFFFFFFFFu);
    };

    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    if (!st::Store::open(fs, "sign-in-walk", st::OpenOptions{}, store).is_ok()) return 1;
    Router host;
    std::unique_ptr<DriverSessionManager> mgr;
    if (!DriverSessionManager::open(*store, host, "srv-guid-walk", "/srv", mgr).is_ok()) return 1;
    mgr->set_wall_wrapper(pass_through_wall);
    // Linked against the library as shipped: a Mock driver starts only for an admin seat, so every AI is admin.
    mgr->set_admin_authority([](const std::string&) { return true; });
    mgr->set_driver_log([](std::string_view) {});
    const char* const ais[] = {"ada", "bo", "cy"};
    for (int i = 0; i < 3; ++i) {
        SessionConfig cfg;
        cfg.session_id = kSessions[i];
        cfg.ai_name = ais[i];
        cfg.account = account_of(kSessions[i]);
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/mock-cli";
        cfg.project_dir = "/srv/proj";
        if (!mgr->create_or_update_session(cfg).is_ok()) return 1;
    }

    std::uint64_t ticks = 0;
    const auto now = [&] { return 1000 + ticks * 2500; };
    std::vector<Record> trace;
    const auto record = [&](std::string op, std::string s = "s1", std::string a = "a") {
        Record r;
        r.op = std::move(op);
        r.s = std::move(s);
        r.a = std::move(a);
        r.clock = ticks;
        for (int i = 0; i < 3; ++i) {
            const SessionSnapshot* snap = mgr->session(kSessions[i]);
            r.held[i] = snap->sign_in_held;
            r.open[i] = snap->open_turn != 0;
            r.queue[i] = snap->queue.size();
        }
        r.out_a = mgr->account_signed_out("a");
        r.out_b = mgr->account_signed_out("b");
        trace.push_back(std::move(r));
    };
    const auto poll = [&](const char* s) {
        for (int i = 0; i < 4; ++i) (void)mgr->poll_session(s, 0, now());
    };
    // The timed check runs at every poll: a go-on that opens is a step of its own.
    const auto settle = [&] {
        for (const char* s : kSessions) {
            const bool was_open = mgr->session(s)->open_turn != 0;
            poll(s);
            if (!was_open && mgr->session(s)->open_turn != 0) record("goon", s);
        }
    };
    // One poll reads the line: a second could run the timed check, which is a step of its own (settle).
    const auto say = [&](const char* s, const proto::DriverMessage& m) {
        host.say(mgr->driver_pid(s), proto::encode_driver_message(m));
        (void)mgr->poll_session(s, 0, now());
    };

    record("init");
    bool fault_fired = false;
    std::size_t proved = 0, restarted_out = 0;
    std::uint64_t n = 0;
    for (std::uint64_t iter = 0; iter < min_steps * 50 && (trace.size() < min_steps || (!faulty.empty() && !fault_fired));
         ++iter) {
        settle();
        const char* s = kSessions[next_rand() % 3];
        const SessionSnapshot* snap = mgr->session(s);
        const std::string text = std::to_string(++n);
        std::uint64_t turn = 0;
        // Ticks are a third of the draws, so that a go-on owed after a sign-in often comes due before a prompt
        // settles it: the walk exercises the timed check, not only the settling.
        std::uint32_t pick = next_rand() % 12;
        if (pick >= 10) pick = 7;
        switch (pick) {
            case 0:
            case 1: {
                const Status st = mgr->submit_prompt(s, "person " + text, &turn, false, now());
                record(st.is_ok() ? "person" : "person_refused", s);  // never refused: the model has no such step
                break;
            }
            case 2: {
                const Status st = mgr->submit_prompt(s, "mail " + text, &turn, true, now());
                record(st.is_ok() ? "mail" : "mail_refused", s);
                break;
            }
            case 3: {
                // A wake goes to an idle session with nothing waiting, or is refused for the hold.
                const bool held = snap->sign_in_held || mgr->account_signed_out(account_of(s));
                if (!held && (snap->open_turn != 0 || !snap->queue.empty())) break;
                const Status st = mgr->send_automated_wake(s, "wake " + text, now());
                record(st.is_ok() ? "wake" : "wake_refused", s);
                break;
            }
            case 4: {
                if (mgr->driver_pid(s) <= 0) break;
                proto::Error e;
                e.cause = "The named account needs a provider sign-in.";
                e.code = proto::ErrorCode::NoCredential;
                if (snap->open_turn != 0) e.turn = snap->open_turn;
                say(s, e);
                record("nocred", s);
                break;
            }
            case 5:
            case 6: {
                if (snap->open_turn == 0) break;
                proto::Done d;
                d.turn = snap->open_turn;
                d.outcome = proto::Outcome::Ok;
                const bool out_before = mgr->account_signed_out(account_of(s));
                say(s, d);
                const bool out_after = mgr->account_signed_out(account_of(s));
                if (out_before && !out_after) ++proved;  // a driver started after the refusal answered
                if (faulty == "outputlifts" && out_after) {
                    (void)mgr->clear_account_sign_in_hold(account_of(s), now());
                    fault_fired = true;
                }
                record("done", s);
                break;
            }
            case 7: {
                ++ticks;
                record("tick");
                settle();
                break;
            }
            case 8: {
                // Mostly the drawn session's own account, so a sign-in often follows its refusal soon.
                const char* a = (next_rand() % 4) ? account_of(s) : (std::strcmp(account_of(s), "a") ? "a" : "b");
                if (!mgr->account_signed_out(a)) break;
                (void)mgr->clear_account_sign_in_hold(a, now());
                record("signin", "s1", a);
                break;
            }
            case 9: {
                // The person's /restart of an idle session, then their prompt (a restart alone leaves the AI stopped).
                if (snap->open_turn != 0 || next_rand() % 2) break;
                const bool out_before = mgr->account_signed_out(account_of(s));
                if (!mgr->restart_driver(s, true, now(), nullptr).is_ok() ||
                    !mgr->submit_prompt(s, "person " + text, &turn, false, now()).is_ok()) {
                    std::fprintf(stderr, "sign_in_walk: a restart, or the prompt after it, was refused\n");
                    return 1;
                }
                if (out_before) ++restarted_out;
                record("restart", s);
                break;
            }
            default:
                break;
        }
    }
    if (trace.size() < min_steps) {
        std::fprintf(stderr, "sign_in_walk: only %zu records\n", trace.size());
        return 1;
    }
    if (!faulty.empty() && !fault_fired) {
        std::fprintf(stderr, "sign_in_walk: --faulty-%s: the fault was never reached in %zu records\n",
                     faulty.c_str(), trace.size());
        return 1;
    }

    std::ofstream out(out_path);
    if (!out) return 1;
    out << "-------------------- MODULE AppDriversSignInTraceData --------------------\n"
        << "EXTENDS Naturals\n\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) {
        const Record& r = trace[i];
        out << "  [op |-> \"" << r.op << "\", s |-> \"" << r.s << "\", a |-> \"" << r.a << "\", clock |-> "
            << r.clock << ",\n   held |-> [s1 |-> " << tbool(r.held[0]) << ", s2 |-> " << tbool(r.held[1])
            << ", s3 |-> " << tbool(r.held[2]) << "], open |-> [s1 |-> " << tbool(r.open[0]) << ", s2 |-> "
            << tbool(r.open[1]) << ", s3 |-> " << tbool(r.open[2]) << "], queue |-> [s1 |-> " << r.queue[0]
            << ", s2 |-> " << r.queue[1] << ", s3 |-> " << r.queue[2] << "], outA |-> " << tbool(r.out_a)
            << ", outB |-> " << tbool(r.out_b) << "]";
        if (i + 1 < trace.size()) out << ",";
        out << "\n";
    }
    out << ">>\n=============================================================================\n";
    out.close();
    std::size_t holds = 0, signins = 0, goons = 0, refused = 0;
    for (const auto& r : trace) {
        if (r.op == "nocred") ++holds;
        if (r.op == "signin") ++signins;
        if (r.op == "goon") ++goons;
        if (r.op.find("_refused") != std::string::npos) ++refused;
    }
    std::printf("AppDriversSignInTraceData: %zu records (%zu refusals of a login, %zu sign-ins, %zu go-ons in all, "
                "%zu of them by the timed check, %zu refused prompts, %zu logins proved by a fresh driver's turn)\n",
                trace.size(), holds, signins, host.go_ons, goons, refused, proved);
    // Every walk the checks run must hold the case, or the model is not bound to it.
    if (faulty.empty() && (proved == 0 || restarted_out == 0)) {
        std::fprintf(stderr, "sign_in_walk: no turn of a fresh driver signed an account in, or no restart while out\n");
        return 1;
    }
    std::printf("records %zu\n", trace.size());
    return 0;
}
