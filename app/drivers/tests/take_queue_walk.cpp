// Trace walk: drives the real session manager (app/drivers/sessions.h, take_queue.cpp) with a seeded random walk of the
// person, other AIs and the driver, and writes what the manager and the lines it gave the driver show after each step as
// AppTakeQueueTraceData.tla, for TLC to check against models/AppTakeQueue.tla (models/AppTakeQueueTrace.tla).
// No process, clock, socket or file of its own but the trace.
//
//   app_drivers_take_queue_walk <seed> <steps> <out.tla> [--faulty-stop | --faulty-stop-agents | --faulty-leave-call]
//
// An even seed's driver is Claude's, which gives back a message it did not take into its turn; an odd one's is the mock
// protocol's, to which the queue goes as the next turn.
//
// Faults, each of which TLC must reject: stop (the empty Enter is a plain stop: the queue goes one prompt a turn);
// stop-agents (it also stops the turn it leaves running, whatever runs); leave-call (it leaves the AI in its tool call).
#include "sessions.h"

#include <algorithm>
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

constexpr std::uint32_t kMaxAgents = 2;
const char* const kSid = "s1";
const char* const kJoin = "\n\n";

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "take_queue_walk: %s\n", why.c_str());
    std::exit(1);
}

void ok(const Status& s, const char* what) {
    if (!s.is_ok()) fail(std::string(what) + ": " + s.message());
}

std::string token(std::size_t id) { return "#" + std::to_string(id) + ";"; }

// The prompts a text carries, by id: every "#<n>;" in it.
std::vector<std::size_t> tokens(std::string_view text) {
    std::vector<std::size_t> out;
    for (std::size_t at = text.find('#'); at != std::string_view::npos; at = text.find('#', at + 1)) {
        std::size_t end = at + 1;
        while (end < text.size() && text[end] >= '0' && text[end] <= '9') ++end;
        if (end == at + 1 || end >= text.size() || text[end] != ';') continue;
        out.push_back(std::strtoull(std::string(text.substr(at + 1, end - at - 1)).c_str(), nullptr, 10));
    }
    return out;
}

std::string seq(const std::vector<std::size_t>& ids) {
    std::string out = "<<";
    for (std::size_t i = 0; i < ids.size(); ++i) out += (i ? ", " : "") + std::to_string(ids[i]);
    return out + ">>";
}

const char* tla(bool b) { return b ? "TRUE" : "FALSE"; }

std::string field(std::string_view line, std::string_view key) {
    const std::string open = "\"" + std::string(key) + "\":\"";
    const auto at = line.find(open);
    if (at == std::string_view::npos) return {};
    const auto from = at + open.size();
    return std::string(line.substr(from, line.find('"', from) - from));
}

class Walk {
public:
    Walk(std::uint64_t seed, bool claude, std::string fault)
        : rng_(seed * 0x9E3779B97F4A7C15ULL + 1), claude_(claude), fault_(std::move(fault)) {
        host_.ends_on_eof = true;
        host_.set_reply_handler([this](std::string_view line) {
            const auto ids = tokens(line);
            if (!ids.empty()) {
                prompts_.push_back(ids);
                uuids_.push_back(field(line, "uuid"));
            } else if (line.find(claude_ ? "\"interrupt\"" : "\"stop\"") != std::string_view::npos) {
                stop_line_ = true;
            }
            return std::vector<std::string>{};
        });
        if (!st::Store::open(mem_, "walk", st::OpenOptions{}, store_).is_ok()) fail("cannot open the store");
        ok(DriverSessionManager::open(*store_, host_, "srv1", "/srv", mgr_), "open");
        mgr_->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                  std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        mgr_->set_admin_authority([](const std::string&) { return true; });
        mgr_->set_end_calls([this](const std::string&) {
            if (!call_ || claude_) return false;     // Claude's goes on, as in v1
            if (fault_ == "leave-call") {
                fault_fired_ = true;
                return false;
            }
            ended_call_ = true;
            call_ = false;
            return true;
        });
        SessionConfig cfg;
        cfg.session_id = kSid;
        cfg.ai_name = "ada";
        cfg.harness = claude_ ? Harness::Claude : Harness::Mock;
        cfg.binary = "/bin/driver";
        ok(mgr_->create_or_update_session(cfg), "create");
    }

    void run(std::size_t steps) {
        while (trace_.size() < steps) {
            const auto ops = enabled();
            step(ops[below(ops.size())]);
        }
    }

    // What the check is about happened: the queue joined under child agents that went on and, to a driver that takes a
    // message into its turn, written into it and given back, and asked while the open turn's prompt was not yet written; to the other, still to be joined over a missing login. A faulty walk: the fault fired.
    bool fired() const { return fault_.empty() ? (claude_ || ended_call_) && joined_ && kept_agents_ && (claude_ ? into_turn_ && given_back_ && taken_unsent_ : failed_joined_)
                                               : fault_fired_; }

    void write(const std::string& path) const {
        std::ofstream out(path);
        out << "---- MODULE AppTakeQueueTraceData ----\n\\* Written by app/drivers/tests/take_queue_walk.cpp.\n"
            << "EXTENDS Naturals, Sequences\nTracePrompts == " << next_ << "\nTraceMaxExits == " << exits_
            << "\nTraceMaxAgents == " << kMaxAgents << "\nTraceSteers == " << tla(claude_) << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        out.close();
        if (!out) fail("cannot write " + path);
        std::printf("records %zu\n", trace_.size());
    }

private:
    std::size_t below(std::size_t n) {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 7;
        rng_ ^= rng_ << 17;
        return static_cast<std::size_t>(rng_ % n);
    }

    const SessionSnapshot& snap() const { return *mgr_->session(kSid); }
    std::size_t persons_queued() const {
        std::size_t n = 0;
        for (const auto& p : snap().queue) n += !p.is_peer && !p.is_wake ? 1 : 0;
        return n;
    }

    std::vector<const char*> enabled() const {
        // Another AI's prompt is refused while the login is missing: its sender keeps it (sign_in.cpp).
        if (snap().sign_in_held) return {"signedin", "take", "signedin"};
        std::vector<const char*> ops = {"take", "take"};
        const bool open = snap().open_turn != 0;
        if (open && !stopping_) ops.push_back(call_ ? "call-" : "call+");
        if (own_) ops.push_back("own-");
        else if (claude_ && open && !stopping_ && into_.empty() && snap().queue.empty() && !agents_.empty()) ops.push_back("own+");
        // The queue is kept short, so that turns end often enough for what the walk is about.
        if (snap().queue.size() < 5) ops.insert(ops.end(), {"send", "send", "send"});
        if (snap().queue.size() < 5) ops.push_back("peer");
        if (!snap().driver_down && below_rare()) ops.push_back("slate");
        if (open && own_) {
            if (below_rare()) ops.push_back("exit");
        } else if (open) {
            ops.insert(ops.end(), {"done", "done"});
            // The mock protocol names an error; Claude's failures are tests/take_queue_test.cpp's.
            if (!claude_) ops.push_back(below_rare() ? "nologin" : "error");
            if (below_rare()) ops.push_back("exit");
            if (agents_.size() < kMaxAgents) ops.push_back("agent+");
            if (!agents_.empty()) ops.push_back("agent-");
        }
        return ops;
    }
    bool below_rare() const { return trace_.size() % 3 == 0; }

    void poll() { ok(mgr_->poll_session(kSid, 0, ++now_), "poll"); }

    void say_agents(const std::string& id, bool start) {
        if (claude_) {
            host_.enqueue_stdout_all(start ? R"({"type":"system","subtype":"task_started","task_id":")" + id +
                                                 R"(","task_type":"local_agent","is_backgrounded":true,"description":"w"})"
                                           : R"({"type":"system","subtype":"task_notification","task_id":")" + id +
                                                 R"(","status":"completed"})");
            return;
        }
        proto::ChildAgents msg;
        msg.count = static_cast<std::uint32_t>(agents_.size());
        host_.enqueue_stdout_all(proto::encode_driver_message(msg));
    }

    void end_turn() {
        if (!claude_) {
            proto::Done done;
            done.turn = snap().open_turn;
            done.outcome = stopping_ ? proto::Outcome::Stopped : proto::Outcome::Ok;
            host_.enqueue_stdout_all(proto::encode_driver_message(done));
            return;
        }
        const std::string result = R"({"type":"result","subtype":"success","is_error":false,"result":"r"})";
        if (!into_.empty() && below(2) == 0) {
            // The turn's own end, before the harness reads what was written in. A turn the person stopped is over with it; any
            // other goes on until the harness has answered that too.
            const std::uint64_t ending = snap().open_turn;
            host_.enqueue_stdout_all(result);
            poll();
            if (snap().open_turn != ending) {
                if (!stopping_) fail("a turn ended with a message in it that was not taken in");
                return;
            }
            given_back_ = true;
        } else {
            for (const auto& uuid : into_uuids_) {
                host_.enqueue_stdout_all(R"({"type":"command_lifecycle","state":"completed","command_uuid":")" + uuid +
                                         R"("})");
            }
        }
        host_.enqueue_stdout_all(result);
    }

    void take() {
        const std::size_t queued = persons_queued();
        const bool acts = snap().open_turn != 0 && queued != 0;
        const bool worked = !stopping_;
        if (fault_ == "stop") {
            if (!acts) return;
            ok(mgr_->stop_open_turn(kSid), "stop");
            fault_fired_ = true;
            return;
        }
        ok(mgr_->take_queue(kSid, kJoin, now_), "take");
        taken_unsent_ = taken_unsent_ || (unsent_ && acts);
        joined_ = joined_ || (mgr_->joins_next_take(kSid) && queued > 1);
        kept_agents_ = kept_agents_ || (acts && worked && !agents_.empty() && !stop_line_);
        if (fault_ == "stop-agents" && acts && worked && !agents_.empty() && !stop_line_) {
            ok(mgr_->stop_open_turn(kSid), "stop");
            fault_fired_ = true;
        }
    }

    void step(const std::string& op) {
        prompts_.clear();
        uuids_.clear();
        stop_line_ = false;
        const std::uint64_t before = snap().open_turn;
        const std::int64_t driver = mgr_->driver_pid(kSid);
        const bool joined_before = mgr_->joins_next_take(kSid);
        if (op == "send" || op == "peer") {
            ok(mgr_->submit_prompt(kSid, token(++next_), nullptr, op == "peer", ++now_), op.c_str());
        } else if (op == "take") {
            take();
        } else if (op == "slate") {
            ok(mgr_->blank_slate(kSid), "slate");
        } else if (op == "agent+") {
            agents_.push_back("task-" + std::to_string(++tasks_));
            say_agents(agents_.back(), true);
            poll();
        } else if (op == "agent-") {
            const std::string id = agents_.back();
            agents_.pop_back();
            say_agents(id, false);
            poll();
        } else if (op == "call+" || op == "call-") {
            call_ = op == "call+";
        } else if (op == "done") {
            end_turn();
            poll();
        } else if (op == "own+") {
            // The turn fails on a throttle, which then holds the wake of the turn Claude begins for its agent. It is over when
            // the person's prompt opens a turn, and the own turn runs until its result.
            const std::uint64_t until = now_ / 1000 + 2;
            host_.enqueue_stdout_all(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"overage_window","resetsAt":)" +
                                     std::to_string(until) + "}}");
            host_.enqueue_stdout_all(R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"rate limited"})");
            poll();
            const std::string id = agents_.back();
            agents_.pop_back();
            say_agents(id, false);
            host_.enqueue_stdout_all(R"({"type":"assistant","message":{"id":"own)" + std::to_string(++tasks_) +
                                     R"(","content":[{"type":"text","text":"own"}]}})");
            own_ = true;
            poll();
            now_ = until * 1000 + 1;
            ok(mgr_->submit_prompt(kSid, token(++next_), nullptr, false, now_), op.c_str());
        } else if (op == "own-") {
            host_.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false,"result":"own"})");
            own_ = false;
            poll();
        } else if (op == "error" || op == "nologin") {
            proto::Error error;
            error.turn = snap().open_turn;
            error.cause = "the walk's";
            error.code = op == "error" ? proto::ErrorCode::Harness : proto::ErrorCode::NoCredential;
            host_.enqueue_stdout_all(proto::encode_driver_message(error));
            poll();
            refused_ = refused_ || snap().sign_in_held;
            failed_joined_ = failed_joined_ || (joined_before && snap().sign_in_held);
        } else if (op == "signedin") {
            ok(mgr_->resume_after_sign_in(kSid, ++now_), "sign in");
        } else if (op == "exit") {
            ++exits_;
            agents_.clear();
            own_ = false;
            refused_ = false;
            host_.exit_all(1);
            poll();
        }
        // A stop ends the driver, and one whose login was refused is replaced as a turn opens: its child agents go with it.
        if (driver > 0 && mgr_->driver_pid(kSid) != driver) {
            agents_.clear();
            own_ = false;
            refused_ = false;
        }
        const std::uint64_t turn = snap().open_turn;
        if (op == "take") {
            for (std::size_t i = 0; i < prompts_.size(); ++i) {
                into_.push_back(prompts_[i]);
                into_uuids_.push_back(uuids_[i]);
                into_turn_ = true;
            }
        } else if (op == "own-" && unsent_ && turn == before) {
            if (prompts_.size() != 1 || prompts_[0] != turn_) fail("the own turn ended and the open turn's prompt was not written once");
        } else if (turn != before) {
            into_.clear();
            into_uuids_.clear();
            stopping_ = false;
            turn_.clear();
            if (turn != 0 && own_) {
                if (op != "own+" || !prompts_.empty()) fail(op + " wrote into Claude's own turn");
                turn_ = {next_};
            } else if (turn != 0) {
                if (prompts_.size() != 1) fail(op + " opened a turn with " + std::to_string(prompts_.size()) + " lines");
                turn_ = prompts_[0];
            }
        } else if (!prompts_.empty()) {
            fail(op + " wrote a prompt and opened no turn");
        }
        if (stop_line_ && turn != 0) stopping_ = true;
        if (turn != before || stopping_ || op == "own-") call_ = false;
        unsent_ = own_ && turn != 0 && !stopping_;
        record(op);
    }

    static std::vector<std::size_t> seq_of(const std::vector<std::vector<std::size_t>>& parts) {
        std::vector<std::size_t> out;
        for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
        return out;
    }

    void record(const std::string& op) {
        const auto& s = snap();
        if (s.child_count != agents_.size())
            fail("the manager counts " + std::to_string(s.child_count) + " child agents, the walk " +
                 std::to_string(agents_.size()));
        const char* phase = s.open_turn != 0 ? (stopping_ ? "stopping" : "working") : s.sign_in_held ? "signin" : s.driver_down ? "down" : "idle";
        // Every prompt given to the driver is in the conversation once, given back or not.
        std::vector<std::size_t> shown;
        for (const auto& t : s.transcript) {
            if (t.kind != SessionSnapshot::TranscriptItem::Kind::UserPrompt) continue;
            for (const auto id : tokens(t.text)) shown.push_back(id);
        }
        for (const auto& given : {seq_of(into_), turn_}) {  // the unwritten one too: its turn is open
            for (const auto id : given) {
                if (std::count(shown.begin(), shown.end(), id) == 0) fail("prompt " + std::to_string(id) + " is not shown");
            }
        }
        std::sort(shown.begin(), shown.end());
        if (std::adjacent_find(shown.begin(), shown.end()) != shown.end()) fail(op + ": a prompt is shown twice");
        std::string queue = "<<";
        for (const auto& p : s.queue) {
            if (p.is_wake) fail("a wake the walk never made is queued");
            queue += std::string(queue.size() > 2 ? ", " : "") + "[ids |-> " + seq(tokens(p.text)) + ", peer |-> " +
                     tla(p.is_peer) + "]";
        }
        std::string into = "<<";
        for (std::size_t i = 0; i < into_.size(); ++i) into += (i ? ", " : "") + seq(into_[i]);
        trace_.push_back("[op |-> \"" + op + "\", phase |-> \"" + phase + "\", turn |-> " + seq(turn_) + ", q |-> " +
                         queue + ">>, join |-> " + tla(mgr_->joins_next_take(kSid)) + ", held |-> " +
                         tla(s.stopped_by_person) + ", agents |-> " + std::to_string(s.child_count) + ", unsent |-> " + tla(unsent_) + ", call |-> " + tla(call_) + ", into |-> " +
                         into + ">>]");
    }

    std::uint64_t rng_;
    bool claude_;
    std::string fault_;
    st::MemFs mem_;
    std::unique_ptr<st::Store> store_;
    MockProcessHost host_;
    std::unique_ptr<DriverSessionManager> mgr_;
    std::uint64_t now_ = 1000;
    std::size_t next_ = 0;
    std::size_t tasks_ = 0;
    std::size_t exits_ = 0;
    std::vector<std::string> agents_;
    std::vector<std::vector<std::size_t>> prompts_;     // written to the driver in this step
    std::vector<std::string> uuids_;
    bool stop_line_ = false;
    std::vector<std::size_t> turn_;
    std::vector<std::vector<std::size_t>> into_;
    std::vector<std::string> into_uuids_;
    bool stopping_ = false;
    bool joined_ = false;
    bool kept_agents_ = false;
    bool into_turn_ = false;
    bool given_back_ = false;
    bool own_ = false;              // Claude is in a turn it began itself
    bool unsent_ = false;           // and the open turn's prompt waits for its end
    bool taken_unsent_ = false;
    bool call_ = false;             // the AI is in a tool call the person's message ends
    bool ended_call_ = false;
    bool refused_ = false;          // the driver's login was refused, and no turn has opened since
    bool failed_joined_ = false;
    bool fault_fired_ = false;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    std::string fault;
    if (argc == 5 && std::strncmp(argv[4], "--faulty-", 9) == 0) fault = argv[4] + 9;
    if (argc < 4 || argc > 5 || (argc == 5 && fault != "stop" && fault != "stop-agents" && fault != "leave-call")) {
        std::fprintf(stderr, "usage: app_drivers_take_queue_walk <seed> <steps> <out.tla> [--faulty-stop | --faulty-stop-agents | --faulty-leave-call]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    // A walk that never did what its check is about would pass for the wrong reason: the seed's next attempts are tried.
    for (std::uint64_t attempt = 0; attempt < 200; ++attempt) {
        Walk walk(seed * 1000 + attempt, seed % 2 == 0, fault);
        walk.run(steps);
        if (!walk.fired()) continue;
        walk.write(argv[3]);
        return 0;
    }
    fail("no walk from seed " + std::to_string(seed) + " did what its check is about");
}
