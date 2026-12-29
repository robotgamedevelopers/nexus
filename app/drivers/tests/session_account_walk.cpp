// Trace walk: drives the real session manager (app/drivers/sessions.h, session_account.cpp) with a seeded random walk of
// the person's prompts and choices of account, the driver's turns, limits and child agents, and restarts of the server,
// and writes what the manager shows after each step as AppSessionAccountTraceData.tla, for TLC to check against
// models/AppSessionAccount.tla (models/AppSessionAccountTrace.tla). Each account has a program of its own, so the account
// a driver really runs on is read from its launch. No process, clock, socket or file of its own but the trace.
//
//   app_drivers_session_account_walk <seed> <steps> <out.tla> [--faulty-relabel]
//
// The fault, which TLC must reject: the session's record is given the account at once, its running driver not.
#include "sessions.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

const char* const kSid = "1";
constexpr std::size_t kMaxQueue = 3;
constexpr std::uint32_t kMaxKids = 2;

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "session_account_walk: %s\n", why.c_str());
    std::exit(1);
}

void ok(const Status& s, const std::string& what) {
    if (!s.is_ok()) fail(what + ": " + s.message());
}

std::string account(std::size_t n) { return "acct-" + std::to_string(n); }
std::string program(std::size_t n) { return "/bin/driver-" + std::to_string(n); }
std::size_t number(const std::string& name) {
    return name.empty() ? 0 : std::strtoull(name.substr(name.rfind('-') + 1).c_str(), nullptr, 10);
}

class Walk {
public:
    Walk(std::uint64_t seed, bool faulty) : rng_(seed * 0x9E3779B97F4A7C15ULL + 1), faulty_(faulty) {
        if (!st::Store::open(mem_, "walk", st::OpenOptions{}, store_).is_ok()) fail("cannot open the store");
        open();
        SessionConfig cfg;
        cfg.session_id = kSid;
        cfg.ai_name = "ada";
        cfg.harness = Harness::Claude;
        cfg.account = account(1);
        cfg.binary = program(1);
        ok(mgr_->create_or_update_session(cfg), "create");
    }

    void run(std::size_t steps) {
        while (trace_.size() < steps) step();
    }

    // A choice waited for a turn and for a child agent, lifted a limit, came through a restart, and an AI was told to go on.
    bool fired() const {
        return faulty_ ? fault_fired_ : waited_turn_ && waited_agent_ && lifted_ && restarted_ && went_on_ && compacted_;
    }

    void write(const std::string& path) const {
        std::ofstream out(path);
        out << "---- MODULE AppSessionAccountTraceData ----\n\\* Written by app/drivers/tests/session_account_walk.cpp.\n"
            << "EXTENDS Naturals, Sequences\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        out.close();
        if (!out) fail("cannot write " + path);
        std::printf("records %zu\n", trace_.size());
    }

private:
    void open() {
        host_ = std::make_unique<MockProcessHost>();
        ok(DriverSessionManager::open(*store_, *host_, "srv1", "/srv", mgr_), "open");
        mgr_->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                  std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        mgr_->set_admin_authority([](const std::string&) { return true; });
    }

    std::size_t below(std::size_t n) {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 7;
        rng_ ^= rng_ << 17;
        return static_cast<std::size_t>(rng_ % n);
    }

    const SessionSnapshot& snap() const { return *mgr_->session(kSid); }
    // The second poll is the engine's next tick, which finds the session idle.
    void poll() {
        ok(mgr_->poll_session(kSid, 0, ++now_), "poll");
        ok(mgr_->poll_session(kSid, 0, ++now_), "poll");
    }
    void say(const std::string& line) {
        host_->enqueue_stdout_all(line);
        poll();
    }

    void choose() {
        const std::size_t shown = number(snap().shown_account());
        const std::size_t to = (shown + below(2)) % 3 + 1;
        const bool open_before = snap().open_turn != 0;
        const bool out_before = snap().credits.out();
        const std::size_t queued = snap().queue.size();
        // While a turn is open the manager itself refuses this (create_or_update_session): an idle session is relabelled, and
        // nothing goes on there.
        if (faulty_ && !open_before && !out_before && queued == 0 && prompts_ > 0) {
            auto cfg = snap().config;
            cfg.account = account(to);
            ok(mgr_->create_or_update_session(cfg), "relabel");
            fault_fired_ = true;
        } else {
            DriverSessionManager::AccountChange change;
            change.next = {account(to), Harness::Claude, program(to), "", "", ""};
            change.notice = "Switched to " + account(to);
            change.go_on = "go on";
            ok(mgr_->set_account(kSid, std::move(change), ++now_), "choose");
        }
        waited_turn_ = waited_turn_ || (open_before && snap().next_account);
        waited_agent_ = waited_agent_ || (!open_before && snap().next_account);
        lifted_ = lifted_ || (out_before && !snap().credits.out());
        if (snap().child_count == 0) agents_.clear();   // a limit ends the wait for them
        went_on_ = went_on_ || (!open_before && queued == 0 && snap().open_turn != 0);
        record("choose", to);
    }

    void step() {
        const auto& s = snap();
        const bool open = s.open_turn != 0;
        const bool out = s.credits.out();
        switch (below(10)) {
            case 0: case 1:
                if (out || s.queue.size() >= kMaxQueue) return;
                ok(mgr_->submit_prompt(kSid, "p" + std::to_string(++prompts_), nullptr, false, ++now_), "send");
                return record("send");
            case 2: case 3:
                return choose();
            case 4:
                if (!open) return;
                say(R"({"type":"result","subtype":"success","is_error":false,"result":"r"})");
                return record("done");
            case 5:
                if (!open || below(3) != 0) return;
                say(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","resetsAt":1900000000}})");
                say(R"({"type":"result","subtype":"error_during_execution","is_error":true})");
                if (snap().child_count == 0) agents_.clear();
                return record("limit");
            case 6:
                if (!open || agents_.size() >= kMaxKids || below(2) != 0) return;
                agents_.push_back("task-" + std::to_string(++tasks_));
                say(R"({"type":"system","subtype":"task_started","task_id":")" + agents_.back() +
                    R"(","task_type":"local_agent","is_backgrounded":true,"description":"w"})");
                return record("agent+");
            case 7: {
                if (agents_.empty()) return;
                const std::string id = agents_.back();
                agents_.pop_back();
                say(R"({"type":"system","subtype":"task_notification","task_id":")" + id + R"(","status":"completed"})");
                return record("agent-");
            }
            case 8: {
                // Tried whatever runs: refused at work, and then nothing may have changed.
                auto what = DriverSessionManager::Compacted::Done;
                const std::size_t launches = host_->spawned_specs().size();
                const std::size_t queued = s.queue.size();
                ok(mgr_->compact_session(kSid, ++now_, what), "compact");
                if (open || queued != 0) {
                    if (what != DriverSessionManager::Compacted::AtWork || (snap().open_turn != 0) != open ||
                        snap().queue.size() != queued || host_->spawned_specs().size() != launches) {
                        fail("a /compact at work was not refused whole");
                    }
                    return;
                }
                if (what != DriverSessionManager::Compacted::Done) fail("a /compact of an idle session was refused");
                compacted_ = compacted_ || !agents_.empty();
                agents_.clear();
                poll();
                return record("compact");
            }
            default: {
                if (out || !s.queue.empty() || below(3) != 0) return;
                restarted_ = restarted_ || s.next_account.has_value();
                mgr_->shutdown();
                mgr_.reset();
                open_again();
                agents_.clear();
                poll();
                return record("restart");
            }
        }
    }
    void open_again() { open(); }

    std::size_t launched() const {
        const auto& specs = host_->spawned_specs();
        if (specs.empty()) return 0;
        for (const auto& arg : specs.back().argv) {
            if (arg.rfind("/bin/driver-", 0) == 0) return number(arg);
        }
        fail("a driver was started with no program of the walk's");
    }

    void record(const std::string& op, std::size_t to = 0) {
        const auto& s = snap();
        if (s.child_count != agents_.size()) {
            fail(op + ": the manager counts " + std::to_string(s.child_count) + " child agents, the walk " +
                 std::to_string(agents_.size()));
        }
        trace_.push_back("[op |-> \"" + op + "\", to |-> " + std::to_string(to) + ", acct |-> " +
                         std::to_string(number(s.config.account)) + ", next |-> " +
                         std::to_string(s.next_account ? number(s.next_account->account) : 0) + ", turn |-> " +
                         (s.open_turn != 0 ? "TRUE" : "FALSE") + ", kids |-> " + std::to_string(s.child_count) +
                         ", q |-> " + std::to_string(s.queue.size()) + ", out |-> " +
                         std::to_string(s.credits.out() ? number(s.credits.out_account()) : 0) + ", real |-> " +
                         std::to_string(launched()) + "]");
    }

    std::uint64_t rng_;
    bool faulty_;
    st::MemFs mem_;
    std::unique_ptr<st::Store> store_;
    std::unique_ptr<MockProcessHost> host_;
    std::unique_ptr<DriverSessionManager> mgr_;
    std::uint64_t now_ = 1000;
    std::size_t prompts_ = 0;
    std::size_t tasks_ = 0;
    std::vector<std::string> agents_;
    bool waited_turn_ = false;
    bool waited_agent_ = false;
    bool lifted_ = false;
    bool restarted_ = false;
    bool went_on_ = false;
    bool compacted_ = false;    // with child agents at work
    bool fault_fired_ = false;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    const bool faulty = argc == 5 && std::strcmp(argv[4], "--faulty-relabel") == 0;
    if (argc < 4 || argc > 5 || (argc == 5 && !faulty)) {
        std::fprintf(stderr, "usage: app_drivers_session_account_walk <seed> <steps> <out.tla> [--faulty-relabel]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    // A walk that never did what its check is about would pass for the wrong reason: the seed's next attempts are tried.
    for (std::uint64_t attempt = 0; attempt < 200; ++attempt) {
        Walk walk(seed * 1000 + attempt, faulty);
        walk.run(steps);
        if (!walk.fired()) continue;
        walk.write(argv[3]);
        return 0;
    }
    fail("no walk from seed " + std::to_string(seed) + " did what its check is about");
}
