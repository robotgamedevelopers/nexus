// Trace walk: drives the real session manager (app/drivers/sessions.h, limit_moves.cpp) with a seeded random walk of
// prompts, other AIs' messages, answers, usage limits, the server's choice made by chance, stops, resets and restarts of
// the server, and writes what the manager shows after each step as AppLimitMovesTraceData.tla, for TLC to check against
// models/AppLimitMoves.tla (models/AppLimitMovesTrace.tla). No process, clock, socket or file of its own but the trace.
//
//   app_drivers_limit_moves_walk <seed> <steps> <out.tla> [--faulty-forget]
//
// The fault, which TLC must reject: which accounts refused is not said after a restart.
#include "sessions.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
using Waits = SessionSnapshot::Limit::Waits;

const char* const kSid = "1";

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "limit_moves_walk: %s\n", why.c_str());
    std::exit(1);
}
void ok(const Status& s, const std::string& what) {
    if (!s.is_ok()) fail(what + ": " + s.message());
}
std::string account(std::size_t n) { return "acct-" + std::to_string(n); }
std::size_t number(const std::string& text) { return std::strtoull(text.substr(text.rfind('-') + 1).c_str(), nullptr, 10); }

class Walk {
public:
    Walk(std::uint64_t seed, bool faulty) : rng_(seed * 0x9E3779B97F4A7C15ULL + 1), faulty_(faulty) {
        open();
        SessionConfig cfg;
        cfg.session_id = kSid;
        cfg.ai_name = "ada";
        cfg.harness = Harness::Claude;
        cfg.account = account(1);
        cfg.binary = "/bin/claude";
        ok(mgr_->create_or_update_session(cfg), "create");
    }
    void run(std::size_t steps) {
        while (trace_.size() < steps) step();
    }
    bool fired() const {
        for (const char* op : {"person", "peer", "answer", "refused", "refused+reset", "move", "leave", "choose", "reset", "stop",
                               "stopends", "crash", "pin", "unpin"}) {
            if (seen_.count(op) == 0) {
                std::fprintf(stderr, "limit_moves_walk: no %s\n", op);
                return false;
            }
        }
        return !faulty_ || fault_fired_;
    }
    void write(const std::string& path) const {
        std::ofstream out(path);
        out << "---- MODULE AppLimitMovesTraceData ----\n\\* Written by app/drivers/tests/limit_moves_walk.cpp.\n"
            << "EXTENDS Naturals, Sequences\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        out.close();
        if (!out) fail("cannot write " + path);
        std::printf("records %zu\n", trace_.size());
    }

private:
    std::uint64_t below(std::uint64_t n) {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 7;
        rng_ ^= rng_ << 17;
        return rng_ % n;
    }
    void open() {
        mgr_.reset();
        store_.reset();
        if (!st::Store::open(mem_, "walk", st::OpenOptions{}, store_).is_ok()) fail("cannot open the store");
        host_ = std::make_unique<MockProcessHost>();
        host_->ends_on_eof = true;
        ok(DriverSessionManager::open(*store_, *host_, "srv1", "/srv", mgr_), "open");
        mgr_->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv, std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        mgr_->set_admin_authority([](const std::string&) { return true; });
        mgr_->set_limit_chooser(true);
    }
    const SessionSnapshot& snap() const { return *mgr_->session(kSid); }
    void say(const std::string& line) {
        host_->enqueue_stdout_all(line);
        ok(mgr_->poll_session(kSid, 0, ++now_), "poll");
    }
    // A request by its text; what the AI is told to go on with is the turn that was cut.
    std::size_t request(const SessionSnapshot::QueuedPrompt& p) const { return p.is_wake ? cut_turn_ : number(p.text); }
    std::size_t open_request() const {
        if (snap().open_turn == 0) return 0;
        return snap().open_turn_is_wake || !snap().turn_request ? cut_turn_ : number(snap().turn_request->text);
    }
    void record(const std::string& op, std::size_t to = 0) {
        seen_.insert(op);
        const auto& s = snap();
        std::size_t cut = 0;
        std::string q;
        for (std::size_t i = 0; i < s.queue.size(); ++i) {
            if (i == 0 && s.limit.request && s.limit.waits != Waits::No) cut = request(s.queue[i]);
            else q += (q.empty() ? "" : ", ") + std::to_string(request(s.queue[i]));
        }
        std::string tried;
        const bool hide = faulty_ && op == "crash" && !s.limit.tried.empty();
        fault_fired_ = fault_fired_ || hide;
        if (!hide) {
            for (const auto& a : s.limit.tried) tried += (tried.empty() ? "" : ", ") + std::to_string(number(a));
        }
        trace_.push_back("[op |-> \"" + op + "\", to |-> " + std::to_string(to) + ", acct |-> " + std::to_string(number(s.config.account)) +
                         ", open |-> " + std::to_string(open_request()) + ", cut |-> " + std::to_string(cut) + ", q |-> <<" + q +
                         ">>, waits |-> \"" +
                         (s.limit.waits == Waits::No ? "no" : s.limit.waits == Waits::Left ? "left" : "account") + "\", tried |-> {" +
                         tried + "}, stopped |-> " + (s.stopped_by_person ? "TRUE" : "FALSE") + ", held |-> " +
                         (s.credits.held_out(now_) ? "TRUE" : "FALSE") + ", pinned |-> " + (s.account_pinned ? "TRUE" : "FALSE") + "]");
        if (s.open_turn != 0) cut_turn_ = open_request();
    }
    std::size_t other() {
        const std::size_t at = number(snap().config.account);
        const std::size_t to = 1 + below(2);
        return to >= at ? to + 1 : to;
    }
    void go_to(std::size_t to, bool server) {
        // The driver that left the account before is ended by then: a request that waits for one is AppSessionAccount.tla's.
        if (snap().open_turn == 0) {
            for (int i = 0; i < 4; ++i) ok(mgr_->poll_session(kSid, 0, now_ += 2000), "poll");
        }
        DriverSessionManager::AccountChange change;
        change.next = {account(to), Harness::Claude, "/bin/claude", "/srv/home", {}, {}};
        change.after_limit = server;
        if (!server) change.pinned = true;
        ok(mgr_->set_account(kSid, change, ++now_), "account");
    }
    bool peers_wait() const {
        for (const auto& p : snap().queue) {
            if (p.is_peer) return true;
        }
        return snap().open_turn_is_peer || peers_.count(open_request()) != 0;
    }
    void step() {
        const bool open_turn = snap().open_turn != 0;
        const bool stopped = snap().stopped_by_person;
        const auto waits = snap().limit.waits;
        const bool held = snap().credits.held_out(now_);
        switch (below(14)) {
        case 0:
        case 1:
            if (snap().queue.size() > 3) return;
            ok(mgr_->submit_prompt(kSid, "words-" + std::to_string(++sent_), nullptr, false, ++now_), "prompt");
            return record("person");
        case 2:
            if (held || snap().queue.size() > 3 || below(2) != 0) return;
            peers_.insert(++sent_);
            ok(mgr_->submit_prompt(kSid, "words-" + std::to_string(sent_), nullptr, true, ++now_), "message");
            return record("peer");
        case 3:
            if (!open_turn) return;
            {
                const bool doomed = snap().stopped_open_turn == snap().open_turn;
                say(R"({"type":"result","subtype":"success","is_error":false,"result":"r"})");
                return record(doomed ? "stopends" : "answer");
            }
        case 4:
        case 5:
        case 6: {
            if (!open_turn || snap().stopped_open_turn == snap().open_turn) return;
            const bool reset = below(3) != 0 && !peers_wait();
            if (held && !reset) return;     // the time that is known stays
            const std::uint64_t at = now_ / 1000 + 5000;
            say(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour")" +
                (reset ? ",\"resetsAt\":" + std::to_string(at) : std::string()) + "}}");
            say(R"({"type":"result","subtype":"error_during_execution","is_error":true})");
            return record(reset ? "refused+reset" : "refused");
        }
        case 7: {
            if (waits != Waits::Account) return;
            const std::size_t to = other();
            bool leaves = below(3) == 0;    // what is left may be known to be out
            for (const auto& a : snap().limit.tried) leaves = leaves || a == account(to);
            if (leaves) {
                ok(mgr_->leave_at_limit(kSid), "leave");
                return record("leave");
            }
            go_to(to, true);
            return record("move", to);
        }
        case 8: {
            if (open_turn || stopped || below(2) != 0) return;
            const std::size_t to = other();
            go_to(to, false);
            return record("choose", to);
        }
        case 9: {
            if (waits != Waits::Left || !held) return;
            now_ = snap().credits.reset_at() * 1000 + 1;
            bool woke = false;
            ok(mgr_->check_session_credit_reset(kSid, now_, woke), "reset");
            return record("reset");
        }
        case 11:
        case 12: {
            const bool pinned = snap().account_pinned;
            if (!pinned && below(3) != 0) return;
            ok(mgr_->pin_account(kSid, !pinned), "pin");
            return record(pinned ? "unpin" : "pin");
        }
        case 10:
            if (stopped || below(3) != 0) return;
            ok(mgr_->blank_slate(kSid), "stop");
            return record("stop");
        default:
            // A turn cut while its account is known to be out waits for the reset: AppOwedWork.tla's.
            if (below(2) != 0 || (open_turn && held)) return;
            mem_.clean_reboot();
            open();
            record("crash");
            const bool goes = snap().open_turn == 0 && !snap().stopped_by_person && snap().limit.waits == Waits::No && !snap().queue.empty();
            for (int i = 0; i < 3; ++i) ok(mgr_->poll_session(kSid, 0, ++now_), "poll");
            if (goes) record("poll");
        }
    }

    std::uint64_t rng_;
    bool faulty_;
    bool fault_fired_ = false;
    st::MemFs mem_;
    std::unique_ptr<st::Store> store_;
    std::unique_ptr<MockProcessHost> host_;
    std::unique_ptr<DriverSessionManager> mgr_;
    std::uint64_t now_ = 1'000'000;
    std::size_t sent_ = 0;
    std::size_t cut_turn_ = 0;
    std::set<std::size_t> peers_;
    std::set<std::string> seen_;
    std::vector<std::string> trace_;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    const bool faulty = argc > 4 && std::strcmp(argv[4], "--faulty-forget") == 0;
    Walk walk(std::strtoull(argv[1], nullptr, 10), faulty);
    walk.run(std::strtoull(argv[2], nullptr, 10));
    if (!walk.fired()) return 1;
    walk.write(argv[3]);
    return 0;
}
