// Trace walk: drives the real session manager (app/drivers/goal_command.cpp, session_goal.cpp) with a Claude driver and a
// seeded random walk of the person's prompts, goals and stops, Claude's words and turn ends, and restarts of the server,
// and writes what the manager shows after each step as AppGoalCommandTraceData.tla, for TLC to check against
// models/AppGoalCommand.tla (models/AppGoalCommandTrace.tla). No process, clock, socket or file but the trace.
//
//   app_drivers_goal_command_walk <seed> <steps> <out.tla> [--faulty-pass-over]
//
// The fault, which TLC must reject: a prompt after a stop goes as another AI's would, over the clear that is owed.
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

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "goal_command_walk: %s\n", why.c_str());
    std::exit(1);
}

void ok(const Status& s, const std::string& what) {
    if (!s.is_ok()) fail(what + ": " + s.message());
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
        cfg.binary = "/bin/driver";
        ok(mgr_->create_or_update_session(cfg), "create");
    }

    void run(std::size_t steps) {
        while (trace_.size() < steps) step();
    }
    // An owed clear went before a prompt, one was replaced by a new goal, one came through a restart, and a goal was
    // spoken of after the stop.
    bool fired() const { return faulty_ ? fault_fired_ : cleared_ && replaced_ && restarted_ && late_; }

    void write(const std::string& path) const {
        std::ofstream out(path);
        out << "---- MODULE AppGoalCommandTraceData ----\n\\* Written by app/drivers/tests/goal_command_walk.cpp.\n"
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
        host_->set_reply_handler([this](std::string_view line) {
            if (line.find("\"role\":\"user\"") != std::string_view::npos) given_ = what(line);
            return std::vector<std::string>{};
        });
        ok(DriverSessionManager::open(*store_, *host_, "srv1", "/srv", mgr_), "open");
        mgr_->set_admin_authority([](const std::string&) { return true; });
    }

    static std::string what(std::string_view text) {
        for (const char* goal : {"g1", "g2", "clear"}) {
            if (text.find(std::string("/goal ") + goal) != std::string_view::npos) return goal;
        }
        return "p";
    }

    std::size_t below(std::size_t n) {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 7;
        rng_ ^= rng_ << 17;
        return static_cast<std::size_t>(rng_ % n);
    }
    const SessionSnapshot& snap() const { return *mgr_->session(kSid); }
    void say(const std::string& line) {
        host_->enqueue_stdout_all(line);
        ok(mgr_->poll_session(kSid, 0, ++now_), "poll");
    }

    void step() {
        const auto& s = snap();
        const bool open = s.open_turn != 0;
        const bool owed = s.goal_clear_owed;
        switch (below(7)) {
            case 0: case 1: case 2: {
                if (s.queue.size() >= 4) return;
                const char* const kinds[] = {"p", "p", "g1", "g2", "clear"};
                const std::string kind = kinds[below(5)];
                if (kind == "clear" && s.stopped_by_person) return;
                if (kind == "p") {
                    if (faulty_ && owed) {
                        ok(mgr_->end_stop_by_person(kSid, ++now_), "end the stop");
                        ok(mgr_->submit_prompt(kSid, "p", nullptr, true, ++now_), "prompt");
                        fault_fired_ = true;
                    } else {
                        ok(mgr_->submit_prompt(kSid, "p", nullptr, false, ++now_), "prompt");
                        cleared_ = cleared_ || owed;
                    }
                } else {
                    ok(mgr_->set_goal(kSid, kind == "clear" ? "" : kind, 1000, ++now_), "goal");
                    replaced_ = replaced_ || owed;
                }
                return record("give", kind);
            }
            case 3:
                if (!open || given_ == "p" || told_) return;
                told_ = true;
                late_ = late_ || (s.stopped_by_person && given_ != "clear");
                say(R"({"type":"system","subtype":"local_command_output","content":")" +
                    (given_ == "clear" ? std::string("Goal cleared") : "Goal set: " + given_) + "\"}");
                return record("say", given_);
            case 4: case 5:
                if (!open || (given_ != "p" && !told_ && !cut_)) return;     // a command is carried out before its turn ends
                say(R"({"type":"result","subtype":"success","is_error":false,"result":"r"})");
                return record("done", "");
            default:
                if (below(3) == 0) {
                    ok(mgr_->blank_slate(kSid), "stop");
                    cut_ = open;
                    return record("stop", "");
                }
                if (open || below(2) != 0) return;
                restarted_ = restarted_ || owed;
                mgr_->shutdown();
                mgr_.reset();
                this->open();
                return record("restart", "");
        }
    }

    void record(const std::string& op, const std::string& kind) {
        const auto& s = snap();
        if (s.open_turn != turn_) told_ = cut_ = false;
        turn_ = s.open_turn;
        std::string q = "<<";
        for (const auto& p : s.queue) q += std::string(q.size() > 2 ? ", " : "") + "\"" + what(p.text) + "\"";
        trace_.push_back("[op |-> \"" + op + "\", what |-> \"" + kind + "\", q |-> " + q + ">>, turn |-> \"" +
                         (s.open_turn != 0 ? given_ : "none") + "\", shown |-> \"" + s.goal + "\", stopped |-> " +
                         (s.stopped_by_person ? "TRUE" : "FALSE") + ", owed |-> " + (s.goal_clear_owed ? "TRUE" : "FALSE") +
                         "]");
    }

    std::uint64_t rng_;
    bool faulty_;
    st::MemFs mem_;
    std::unique_ptr<st::Store> store_;
    std::unique_ptr<MockProcessHost> host_;
    std::unique_ptr<DriverSessionManager> mgr_;
    std::uint64_t now_ = 1000;
    std::string given_;         // what the last turn's line carried
    std::uint64_t turn_ = 0;
    bool told_ = false;
    bool cut_ = false;
    bool cleared_ = false, replaced_ = false, restarted_ = false, late_ = false, fault_fired_ = false;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    const bool faulty = argc == 5 && std::strcmp(argv[4], "--faulty-pass-over") == 0;
    if (argc < 4 || argc > 5 || (argc == 5 && !faulty)) {
        std::fprintf(stderr, "usage: app_drivers_goal_command_walk <seed> <steps> <out.tla> [--faulty-pass-over]\n");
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
