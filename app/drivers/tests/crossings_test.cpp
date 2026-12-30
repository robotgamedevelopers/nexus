// Where the pieces of the session manager meet: a prompt that crosses a turn Claude began itself, a steer the harness
// refuses, a wake held for a driver that takes no line, a limit that ends a turn the person stopped, an upgrade asked
// while finished work is handed over, and starts that fail before there is a process. Each states v1.0.80's behaviour,
// with the line it comes from. Mock processes only: no real time, sockets or network.
#include "sessions.h"
#include "json.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

int g_checks = 0;

#define CHECK(x)                                                               \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(x)) {                                                            \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #x); \
            std::exit(1);                                                      \
        }                                                                      \
    } while (0)

// The mock host, with the outside world's faults: writes refused while the driver runs on, spawns refused.
class FaultyHost final : public ProcessHost {
public:
    explicit FaultyHost(MockProcessHost& inner) : inner_(inner) {}
    bool refuse_writes = false;
    bool refuse_spawns = false;
    bool eof_before_exit = false;
    int spawn_tries = 0;
    std::string reject_frame_once;
    std::string throw_after_frame_once;
    int rejected_frames = 0;
    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& fds,
                 std::unique_ptr<ProcessHandle>& out) override {
        ++spawn_tries;
        if (refuse_spawns) return Status::failed("spawn refused");
        std::unique_ptr<ProcessHandle> h;
        Status s = inner_.spawn(spec, fds, h);
        if (s.is_ok()) out = std::make_unique<Handle>(std::move(h), *this);
        return s;
    }

private:
    bool rejects(std::string_view line) {
        if (reject_frame_once.empty() || line.find(reject_frame_once) == std::string_view::npos) return false;
        reject_frame_once.clear();
        ++rejected_frames;
        return true;
    }

    class Handle final : public ProcessHandle {
    public:
        Handle(std::unique_ptr<ProcessHandle> h, FaultyHost& host) : h_(std::move(h)), host_(host) {}
        Status write_line(std::string_view line) override {
            if (host_.refuse_writes || host_.rejects(line)) return Status::failed("driver stdin closed");
            return h_->write_line(line);
        }
        ProcessWriteResult write_line_with_evidence(std::string_view line) override {
            if (host_.refuse_writes || host_.rejects(line)) return {Status::failed("driver stdin closed"), true};
            const bool throws = !host_.throw_after_frame_once.empty() &&
                                line.find(host_.throw_after_frame_once) != std::string_view::npos;
            const auto written = h_->write_line_with_evidence(line);
            if (throws) {
                host_.throw_after_frame_once.clear();
                CHECK(written.status.is_ok());
                throw std::runtime_error("the peer steer transport threw after accepting the frame");
            }
            return written;
        }
        Status close_stdin() override { return h_->close_stdin(); }
        Status read_lines(int t, std::vector<std::string>& l, bool& eof) override {
            Status result = h_->read_lines(t, l, eof);
            if (host_.eof_before_exit) eof = true;
            return result;
        }
        ProcessExit poll_exit() override { return h_->poll_exit(); }
        Status terminate(bool force) override { return h_->terminate(force); }
        std::int64_t pid() const override { return h_->pid(); }

    private:
        std::unique_ptr<ProcessHandle> h_;
        FaultyHost& host_;
    };
    MockProcessHost& inner_;
};

struct Rig {
    struct FixtureFs : st::MemFs {
        bool refuse_next_commit = false;
        st::Status ready_to_commit() override {
            if (std::exchange(refuse_next_commit, false)) return st::Status::refused("no spare descriptors");
            return st::Status::ok();
        }
    } mem;
    std::unique_ptr<st::Store> store;
    std::vector<std::string> written;
    MockProcessHost host;
    FaultyHost faulty{host};
    std::unique_ptr<DriverSessionManager> mgr;

    explicit Rig(Harness h) {
        host.ends_on_eof = true;
        host.set_reply_handler([this](std::string_view line) {
            written.emplace_back(line);
            return std::vector<std::string>{};
        });
        CHECK(st::Store::open(mem, "crossings", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, faulty, "srv1", "/srv", mgr).is_ok());
        mgr->set_admin_authority([](const std::string&) { return true; });
        SessionConfig cfg;
        cfg.session_id = "s";
        cfg.ai_name = "ada";
        cfg.harness = h;
        cfg.binary = "/bin/driver";
        if (h != Harness::Mock) cfg.account_home = "/srv/fixture-account";
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    const SessionSnapshot& snap() const { return *mgr->session("s"); }
    void out(std::string_view line, std::uint64_t now) {
        host.enqueue_stdout_all(line);
        CHECK(mgr->poll_session("s", 0, now).is_ok());
    }
    std::string id_of(const char* method) const {
        for (auto it = written.rbegin(); it != written.rend(); ++it) {
            JsonValue v;
            if (parse_json(*it, v).is_ok() && v.get_str("method") == std::string(method) && v.get("id"))
                return v.get("id")->dump();
        }
        CHECK(false);
        return {};
    }
    std::string ai_text() const {
        std::string all;
        for (const auto& t : snap().transcript) {
            if (t.kind == SessionSnapshot::TranscriptItem::Kind::AiText) all += t.text + "|";
        }
        return all + snap().growing_text;
    }
    std::size_t count(const char* needle) const {
        std::size_t n = 0;
        for (const auto& w : written) n += w.find(needle) != std::string::npos ? 1 : 0;
        return n;
    }
};

constexpr const char* kResult = R"({"type":"result","subtype":"success","is_error":false})";
constexpr const char* kBgStart =
    R"({"type":"system","subtype":"task_started","task_id":"bg1","run_id":"r1","task_type":"local_agent","is_backgrounded":true,"description":"audit"})";
constexpr const char* kBgEnd =
    R"({"type":"system","subtype":"task_notification","task_id":"bg1","run_id":"r1","status":"completed","summary":"found two"})";
std::string says(const char* id, const char* text) {
    return std::string(R"({"type":"assistant","message":{"id":")") + id + R"(","content":[{"type":"text","text":")" + text +
           R"("}]}})";
}

// A Claude at rest whose background agent has just finished.
void claude_at_rest_with_a_result(Rig& r) {
    CHECK(r.mgr->submit_prompt("s", "start a background agent", nullptr, false, 1000).is_ok());
    r.out(kBgStart, 1100);
    r.out(kResult, 1200);
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 1);
}

// A Claude whose own turn has begun while a credits hold keeps its wake.
void claude_with_a_held_own_turn(Rig& r) {
    claude_at_rest_with_a_result(r);
    // The account is throttled until a time ahead, so the own turn's wake is held.
    CHECK(r.mgr->submit_prompt("s", "throttled", nullptr, false, 1210).is_ok());
    r.out(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"overage_window","resetsAt":4000}})",
          1220);
    r.out(R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"rate limited"})", 1230);
    CHECK(r.snap().open_turn == 0);
    CHECK(r.snap().credits.holds(1300));
    r.out(kBgEnd, 1300);
    r.out(says("own", "HELD-OWN"), 1400);
    CHECK(r.snap().open_turn == 0 && !r.snap().held_wake.empty());
}

// v1 blankSlate and retire: a stop at rest ends Claude's driver, and with it the turn it would begin by itself for its
// agent's result. The person's prompt goes at once, on a fresh driver, and crosses nothing.
void a_stop_at_rest_leaves_no_own_turn_to_cross() {
    Rig r(Harness::Claude);
    claude_at_rest_with_a_result(r);
    CHECK(r.mgr->blank_slate("s").is_ok());
    CHECK(!r.snap().driver_alive && r.snap().child_count == 0);
    r.out(kBgEnd, 1300);
    r.out(says("own", "OWN-TURN"), 1400);  // nobody reads the driver that ended
    CHECK(r.snap().open_turn == 0 && r.host.spawned_specs().size() == 1);
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("s", "the person's prompt", &turn, false, 1500).is_ok());
    CHECK(turn != 0 && r.snap().open_turn == turn && r.count("the person's prompt") == 1 && r.host.spawned_specs().size() == 2);
    r.out(says("mine", "THE-ANSWER"), 1800);
    r.out(kResult, 1900);
    CHECK(r.snap().open_turn == 0 && r.ai_text().find("OWN") == std::string::npos);
    CHECK(r.ai_text().find("THE-ANSWER") != std::string::npos);
    std::printf("  PASS a_stop_at_rest_leaves_no_own_turn_to_cross\n");
}

// A fresh Claude that waits for the person after a /restart, and has begun a turn by itself: dropped, and interrupted.
void claude_drops_its_own_turn(Rig& r) {
    claude_at_rest_with_a_result(r);
    CHECK(r.mgr->restart_driver("s", 1210).is_ok());
    for (std::uint64_t now = 1220; now < 1300 && !r.snap().await_person; now += 10)
        r.out(R"({"type":"control_response","response":{"subtype":"success","request_id":"init-1","response":{}}})", now);
    CHECK(r.snap().await_person && !r.snap().stopped_by_person && r.snap().driver_alive);
    r.out(says("own", "Claude's own turn"), 1400);
    CHECK(r.snap().open_turn == 0 && r.snap().held_wake.empty());
}

constexpr auto kFirstWaitingPrompt = "first prompt waiting for Claude";
constexpr auto kLaterQueuedPrompt = "later prompt in the queue";

std::uint64_t submit_prompt_behind_claudes_own_turn(Rig& r, bool steer = false) {
    claude_drops_its_own_turn(r);
    std::uint64_t original_turn = 0;
    CHECK(r.mgr->submit_prompt("s", kFirstWaitingPrompt, &original_turn, false, 1500).is_ok());
    if (original_turn == 0 || r.count(kFirstWaitingPrompt)) std::fprintf(stderr, "DEBUG turn %llu open %llu count %zu queue %zu spawned %zu last %s\n", (unsigned long long)original_turn, (unsigned long long)r.snap().open_turn, r.count(kFirstWaitingPrompt), r.snap().queue.size(), r.host.spawned_specs().size(), r.written.back().c_str());
    CHECK(original_turn != 0 && r.snap().open_turn == original_turn && r.count(kFirstWaitingPrompt) == 0);
    if (steer) {
        CHECK(r.mgr->steer_bus_turn("s", "STEER-AFTER-OPENER", BusGive{17, 42}).is_ok());
        CHECK(r.snap().unwritten_turn_gives == std::vector<std::uint64_t>{42});
    }
    CHECK(r.mgr->submit_prompt("s", kLaterQueuedPrompt, nullptr, false, 1510).is_ok());
    CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == kLaterQueuedPrompt);
    return original_turn;
}

void check_first_prompt_appears_once(const Rig& r, std::uint64_t original_turn) {
    std::size_t entries = 0;
    for (const auto& entry : r.snap().transcript) {
        if (entry.kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt && entry.text == kFirstWaitingPrompt) {
            CHECK(entry.turn == original_turn);
            ++entries;
        }
    }
    CHECK(entries == 1);
}

// Cut power on either side of the deferred write. The later prompt also proves that
// recovery drains the queue in order and never repeats the already written opener.
void a_deferred_person_prompt_survives_power_loss() {
    for (const bool written : {false, true}) {
        Rig r(Harness::Claude);
        const auto original_turn = submit_prompt_behind_claudes_own_turn(r);
        if (written) r.out(kResult, 1600);  // only Claude's own turn ended
        CHECK(r.snap().open_turn == original_turn);
        CHECK(r.count(kFirstWaitingPrompt) == (written ? 1u : 0u));
        check_first_prompt_appears_once(r, original_turn);

        r.mem.kill();  // no orderly shutdown checkpoint
        r.mgr.reset();
        r.store.reset();
        r.mem.clean_reboot();
        CHECK(st::Store::open(r.mem, "crossings", st::OpenOptions{}, r.store).is_ok());
        CHECK(DriverSessionManager::open(*r.store, r.faulty, "srv1", "/srv", r.mgr).is_ok());
        r.mgr->set_admin_authority([](const std::string&) { return true; });
        CHECK(r.mgr->session("s") != nullptr);
        std::size_t warnings = 0;
        for (const auto& item : r.snap().transcript) {
            if (item.turn == original_turn && item.kind == SessionSnapshot::TranscriptItem::Kind::Notice &&
                item.text.find("could not confirm delivery") != std::string::npos) ++warnings;
        }
        CHECK(warnings == (written ? 1u : 0u));
        std::size_t retries = 0;
        for (const auto& q : r.snap().queue) {
            if (q.text != kFirstWaitingPrompt) continue;
            CHECK(q.shown && !q.is_peer && !q.is_wake && q.give == 0);
            ++retries;
        }
        CHECK(retries == (written ? 0u : 1u));
        CHECK(r.mgr->poll_session("s", 0, 2000).is_ok());
        CHECK(r.mgr->poll_session("s", 0, 2010).is_ok());
        if (r.snap().open_turn_is_wake) r.out(kResult, 2020);
        if (!written) {
            CHECK(r.snap().open_turn != 0 && !r.snap().open_turn_is_peer && !r.snap().open_turn_is_wake);
            CHECK(r.count(kFirstWaitingPrompt) == 1 && r.count(kLaterQueuedPrompt) == 0);
            r.out(kResult, 2030);
        }
        CHECK(r.snap().open_turn != 0 && r.count(kLaterQueuedPrompt) == 1);
        r.out(kResult, 2040);
        CHECK(r.snap().open_turn == 0 && r.snap().queue.empty());
        CHECK(r.count(kFirstWaitingPrompt) == 1 && r.count(kLaterQueuedPrompt) == 1);
        check_first_prompt_appears_once(r, original_turn);
    }
    std::printf("  PASS a_deferred_person_prompt_survives_power_loss\n");
}

void a_refused_write_checkpoint_sends_nothing() {
    enum class Next { Stop, Reopen, Retry };
    for (const auto next : {Next::Stop, Next::Reopen, Next::Retry}) {
        const bool stop = next == Next::Stop;
        Rig r(Harness::Claude);
        const auto original = submit_prompt_behind_claudes_own_turn(r);
        r.store->set_max_payload_for_test(16);
        r.host.enqueue_stdout_all(kResult);
        CHECK(!r.mgr->poll_session("s", 0, 1600).is_ok());
        CHECK(!r.store->failed() && r.count(kFirstWaitingPrompt) == 0);
        r.store->set_max_payload_for_test(0x7FFFFFFFu);
        if (next == Next::Retry) {
            // The previous result released Claude's own turn, but the checkpoint
            // failed. A result read before this retry cannot answer the person.
            r.out(kResult, 1610);
            CHECK(r.snap().open_turn == original && !r.snap().turn_answered);
            CHECK(r.count(kFirstWaitingPrompt) == 1 && r.count(kLaterQueuedPrompt) == 0);
            r.out(kResult, 1620);
            CHECK(r.count(kFirstWaitingPrompt) == 1 && r.count(kLaterQueuedPrompt) == 1);
            r.out(kResult, 1630);
            CHECK(r.snap().open_turn == 0 && r.snap().queue.empty());
            check_first_prompt_appears_once(r, original);
            continue;
        }
        if (stop) CHECK(r.mgr->blank_slate("s").is_ok());
        r.mem.kill();
        r.mgr.reset();
        r.store.reset();
        r.mem.clean_reboot();
        CHECK(st::Store::open(r.mem, "crossings", st::OpenOptions{}, r.store).is_ok());
        CHECK(DriverSessionManager::open(*r.store, r.faulty, "srv1", "/srv", r.mgr).is_ok());
        CHECK(r.snap().stopped_by_person == stop);
        CHECK(r.snap().queue.size() == (stop ? 0u : 2u));
        if (!stop && !r.snap().queue.empty()) CHECK(r.snap().queue.front().text == kFirstWaitingPrompt);
        check_first_prompt_appears_once(r, original);
    }
}

// A prompt accepted behind Claude's own turn is still owed if shutdown cuts the wait.
void an_unwritten_person_prompt_survives_ordered_shutdown() {
    for (const bool stopped : {true, false}) {
        Rig r(Harness::Claude);
        const auto original_turn = submit_prompt_behind_claudes_own_turn(r);
        if (stopped) CHECK(r.mgr->blank_slate("s").is_ok());

        std::uint64_t clock = 2000;
        r.mgr->end_drivers([&] { return clock; }, [&](int ms) { clock += static_cast<std::uint64_t>(ms); });
        r.mgr->shutdown();
        r.mgr.reset();
        r.store.reset();
        CHECK(st::Store::open(r.mem, "crossings", st::OpenOptions{}, r.store).is_ok());
        CHECK(DriverSessionManager::open(*r.store, r.faulty, "srv1", "/srv", r.mgr).is_ok());
        r.mgr->set_admin_authority([](const std::string&) { return true; });
        CHECK(r.mgr->poll_session("s", 0, clock + 10).is_ok());
        CHECK(r.mgr->poll_session("s", 0, clock + 20).is_ok());

        if (stopped) {
            CHECK(r.snap().stopped_by_person && r.snap().open_turn == 0 && r.snap().queue.empty());
            CHECK(r.count(kFirstWaitingPrompt) == 0 && r.count(kLaterQueuedPrompt) == 0);
        } else {
            // The separate own turn can still owe a wake. Finishing it must release the original prompt first.
            if (r.snap().open_turn_is_wake) {
                CHECK(r.count(kFirstWaitingPrompt) == 0 && r.count(kLaterQueuedPrompt) == 0);
                r.out(kResult, clock + 21);
            }
            CHECK(r.snap().open_turn != 0 && r.count(kFirstWaitingPrompt) == 1 && r.count(kLaterQueuedPrompt) == 0);
            JsonValue frame;
            CHECK(parse_json(r.written.back(), frame).is_ok());
            const auto* message = frame.get("message");
            CHECK(message != nullptr);
            const auto content = message->get_str("content").value_or("");
            const std::string_view first = kFirstWaitingPrompt;
            CHECK(content.size() >= first.size() && content.compare(content.size() - first.size(), first.size(), first) == 0);
            r.out(kResult, clock + 30);
            CHECK(r.count(kFirstWaitingPrompt) == 1 && r.count(kLaterQueuedPrompt) == 1);
            r.out(kResult, clock + 40);
            CHECK(r.snap().open_turn == 0 && r.snap().queue.empty());
        }

        check_first_prompt_appears_once(r, original_turn);
    }
    std::printf("  PASS an_unwritten_person_prompt_survives_ordered_shutdown\n");
}

// Neither an immediate shutdown nor a power cut has an ordered end_drivers checkpoint.
// A second cut before polling must leave the accepted steer owed exactly once.
void an_unwritten_person_steer_survives_shutdown(bool power_cut) {
    Rig r(Harness::Claude);
    const auto original_turn = submit_prompt_behind_claudes_own_turn(r);
    constexpr auto steer = "a steer waiting behind the first prompt";
    constexpr auto note = "a delivery notice waiting behind the steer";
    CHECK(r.mgr->steer_open_turn("s", steer, true, nullptr, 1520).is_ok());
    CHECK(r.mgr->steer_open_turn("s", note, false, nullptr, 1530).is_ok());
    CHECK(r.snap().pending_steers.size() == 2);
    CHECK(r.snap().pending_steers.front().text == steer && r.snap().pending_steers.front().person);
    CHECK(r.snap().pending_steers.back().text == note && !r.snap().pending_steers.back().person &&
          r.snap().pending_steers.back().give == 0);
    CHECK(r.count(kFirstWaitingPrompt) == 0 && r.count(steer) == 0 && r.count(kLaterQueuedPrompt) == 0);
    CHECK(r.count(note) == 0);

    for (int reopen = 0; reopen < (power_cut ? 2 : 1); ++reopen) {
        if (power_cut) r.mem.kill();
        else r.mgr->shutdown();
        r.mgr.reset();
        r.store.reset();
        if (power_cut) r.mem.clean_reboot();
        CHECK(st::Store::open(r.mem, "crossings", st::OpenOptions{}, r.store).is_ok());
        CHECK(DriverSessionManager::open(*r.store, r.faulty, "srv1", "/srv", r.mgr).is_ok());
        CHECK(!r.snap().stopped_by_person);
        CHECK(r.count(kFirstWaitingPrompt) == 0 && r.count(steer) == 0 && r.count(kLaterQueuedPrompt) == 0);
        CHECK(r.count(note) == 0);
    }
    r.mgr->set_admin_authority([](const std::string&) { return true; });
    CHECK(r.mgr->poll_session("s", 0, 2010).is_ok());
    CHECK(r.mgr->poll_session("s", 0, 2020).is_ok());
    if (r.snap().open_turn_is_wake) {
        CHECK(r.count(kFirstWaitingPrompt) == 0 && r.count(steer) == 0 && r.count(kLaterQueuedPrompt) == 0);
        CHECK(r.count(note) == 0);
        r.out(kResult, 2030);
    }
    CHECK(r.count(kFirstWaitingPrompt) == 1 && r.count(steer) == 0 && r.count(kLaterQueuedPrompt) == 0);
    CHECK(r.count(note) == 0);
    r.out(kResult, 2040);
    CHECK(r.count(steer) == 1 && r.count(note) == 0 && r.count(kLaterQueuedPrompt) == 0);
    r.out(kResult, 2050);
    CHECK(r.snap().open_turn_is_peer && r.count(note) == 1 && r.count(kLaterQueuedPrompt) == 0);
    r.out(kResult, 2060);
    CHECK(r.count(kLaterQueuedPrompt) == 1);
    r.out(kResult, 2070);
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty());
    CHECK(r.count(kFirstWaitingPrompt) == 1 && r.count(steer) == 1 && r.count(kLaterQueuedPrompt) == 1);
    CHECK(r.count(note) == 1);
    check_first_prompt_appears_once(r, original_turn);
    std::printf("  PASS an_unwritten_person_steer_survives_%s\n", power_cut ? "two_power_cuts" : "immediate_shutdown");
}

// An orderly end keeps an unwritten /goal the command it was, not shown yet; what was written as words stays words.
void an_unwritten_goal_survives_shutdown_as_a_command() {
    Rig r(Harness::Claude);
    (void)submit_prompt_behind_claudes_own_turn(r);
    CHECK(r.mgr->steer_open_turn("s", "/goal win", true, nullptr, 1520).is_ok());
    CHECK(r.mgr->steer_open_turn("s", "as words", true, nullptr, 1530).is_ok());
    CHECK(r.snap().pending_steers.size() == 2 && r.count("/goal win") == 0);
    r.mgr->shutdown();
    CHECK(DriverSessionManager::open(*r.store, r.faulty, "srv1", "/srv", r.mgr).is_ok());
    const auto& queue = r.snap().queue;
    const auto find = [&](std::string_view text) {
        const auto at = std::find_if(queue.begin(), queue.end(), [&](const auto& q) { return q.text == text; });
        CHECK(at != queue.end());
        return *at;
    };
    CHECK(find("/goal win").command && !find("/goal win").shown && !find("as words").command);
    std::printf("  PASS an_unwritten_goal_survives_shutdown_as_a_command\n");
}

void an_unwritten_person_prompt_survives_driver_exit() {
    Rig r(Harness::Claude);
    const auto original_turn = submit_prompt_behind_claudes_own_turn(r);

    r.host.exit_all(1);
    CHECK(r.mgr->poll_session("s", 0, 1600).is_ok());
    // Allow the first driver-recovery backoff to expire (recovery.h).
    CHECK(r.mgr->poll_session("s", 0, 6600).is_ok());
    CHECK(r.mgr->poll_session("s", 0, 6601).is_ok());
    CHECK(r.host.spawned_specs().size() == 2);
    if (r.snap().open_turn_is_wake) {
        CHECK(r.count(kFirstWaitingPrompt) == 0 && r.count(kLaterQueuedPrompt) == 0);
        r.out(kResult, 6602);
    }
    CHECK(r.snap().open_turn != 0 && r.count(kFirstWaitingPrompt) == 1 && r.count(kLaterQueuedPrompt) == 0);

    r.out(kResult, 6700);
    CHECK(r.count(kFirstWaitingPrompt) == 1 && r.count(kLaterQueuedPrompt) == 1);
    r.out(kResult, 6800);
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty());
    check_first_prompt_appears_once(r, original_turn);
    std::printf("  PASS an_unwritten_person_prompt_survives_driver_exit\n");
}

// What rides on a turn's prompt goes with a line the driver is given now. One that waits for Claude's own turn may come back
// to the queue unread: it carries nothing, and the next turn does; a command carries nothing at all.
void nothing_rides_on_a_line_that_waits() {
    Rig r(Harness::Claude);
    claude_with_a_held_own_turn(r);
    int taken = 0;
    r.mgr->set_turn_rider([&](const std::string&, const std::string&) { return TurnRider{"\n\nRIDING-NOTES", [&] { ++taken; }}; });
    CHECK(r.mgr->submit_prompt("s", "first-prompt", nullptr, false, 1500).is_ok());
    CHECK(r.snap().open_turn != 0 && r.count("first-prompt") == 0 && taken == 0);
    r.out(kResult, 1600);
    CHECK(r.count("first-prompt") == 1 && r.count("RIDING-NOTES") == 0 && taken == 0);
    r.out(kResult, 1700);
    CHECK(r.mgr->submit_prompt("s", "/goal win", nullptr, false, 1800).is_ok());
    CHECK(r.count("/goal win") == 1 && r.count("RIDING-NOTES") == 0 && taken == 0);
    r.out(kResult, 1900);
    CHECK(r.mgr->submit_prompt("s", "second-prompt", nullptr, false, 2000).is_ok());
    CHECK(r.count("second-prompt") == 1 && r.count("RIDING-NOTES") == 1 && taken == 1);
    for (const auto& item : r.snap().transcript) CHECK(item.text.find("RIDING-NOTES") == std::string::npos);
    std::printf("  PASS nothing_rides_on_a_line_that_waits\n");
}

void a_cut_steer_stays_after_the_restored_opener(bool resuming) {
    Rig r(Harness::Claude);
    constexpr std::uint64_t now = 4000 * 1000ULL + 1;
    std::uint64_t original = 0;
    if (resuming) {
        original = submit_prompt_behind_claudes_own_turn(r, true);
    } else {
        // Let the throttle expire without polling the held wake. This opener has no
        // stop-lifting priority that could conceal a failure to preserve its order.
        claude_with_a_held_own_turn(r);
        CHECK(r.mgr->submit_prompt("s", kFirstWaitingPrompt, &original, false, now).is_ok());
        CHECK(original != 0 && r.count(kFirstWaitingPrompt) == 0);
        CHECK(r.mgr->steer_bus_turn("s", "STEER-AFTER-OPENER", BusGive{17, 42}).is_ok());
        CHECK(r.mgr->submit_prompt("s", kLaterQueuedPrompt, nullptr, false, now + 10).is_ok());
    }
    CHECK(r.snap().deferred_person_prompt && r.snap().deferred_person_prompt->resumes_stopped_session == resuming);
    // Cut again after recovery transfers the unwritten steer into the session queue.
    CHECK(r.snap().unwritten_turn_gives == std::vector<std::uint64_t>{42});
    CHECK(!r.mgr->has_queued_bus_attempt(42));
    for (int i = 0; i != 2; ++i) {
        r.mem.kill();
        r.mgr.reset();
        r.store.reset();
        r.mem.clean_reboot();
        CHECK(st::Store::open(r.mem, "crossings", st::OpenOptions{}, r.store).is_ok());
        CHECK(DriverSessionManager::open(*r.store, r.faulty, "srv1", "/srv", r.mgr).is_ok());
        CHECK(r.mgr->has_queued_bus_attempt(42));
        CHECK(r.count(kFirstWaitingPrompt) == 0 && r.count("STEER-AFTER-OPENER") == 0);
        const auto record = whole_session_record(*r.store, "s");
        SessionSnapshot saved;
        CHECK(record && decode_session_record(record->value, saved).is_ok());
        CHECK(saved.cut_gives.empty() && saved.unwritten_cut_gives.empty() && saved.pending_steers.empty());
        const auto& q = saved.queue;
        const auto offset = !q.empty() && q.front().is_wake ? 1u : 0u;
        CHECK(q.size() == offset + 3);
        if (q.size() != offset + 3) return;
        CHECK(q[offset].text == kFirstWaitingPrompt && q[offset].resumes_stopped_session == resuming);
        CHECK(q[offset + 1].give == 42 && q[offset + 1].text == "STEER-AFTER-OPENER");
        CHECK(q[offset + 2].text == kLaterQueuedPrompt);
    }
    r.mgr->set_admin_authority([](const std::string&) { return true; });
    CHECK(r.mgr->poll_session("s", 0, now + 20).is_ok());
    CHECK(r.mgr->poll_session("s", 0, now + 30).is_ok());
    if (r.snap().open_turn_is_wake) r.out(kResult, now + 40);
    CHECK(r.count(kFirstWaitingPrompt) == 1 && r.count("STEER-AFTER-OPENER") == 0);
    r.out(kResult, now + 50);
    CHECK(r.count("STEER-AFTER-OPENER") == 1 && r.count(kLaterQueuedPrompt) == 0);
    r.out(kResult, now + 60);
    r.out(kResult, now + 70);
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty() && !r.mgr->has_queued_bus_attempt(42));
    CHECK(r.count(kFirstWaitingPrompt) == 1 && r.count("STEER-AFTER-OPENER") == 1 && r.count(kLaterQueuedPrompt) == 1);
    check_first_prompt_appears_once(r, original);
}

// Cut on either side of the transcript commit while Claude still holds the opener.
// The display belongs to the original turn, even if the envelope goes out on a later one.
void a_pending_bus_steer_keeps_its_display(bool cut_at_acceptance) {
    Rig r(Harness::Claude);
    const auto turn = submit_prompt_behind_claudes_own_turn(r);
    const std::vector<std::string> display{"VISIBLE-FIRST", "VISIBLE-SECOND"};
    bool accepted = false;
    const auto watcher = r.store->watch({}, [&](const st::WatchBatch&) {
        if (accepted) return;
        accepted = true;
        if (cut_at_acceptance) r.mem.kill();
    });
    const auto result = r.mgr->steer_bus_turn("s", "WIRE-ONLY", BusGive{17, 42}, display);
    r.store->unwatch(watcher);
    CHECK(accepted && r.count("WIRE-ONLY") == 0);
    if (!cut_at_acceptance) {
        CHECK(result.is_ok());
        r.mem.kill();
    }
    const auto check_display = [&] {
        std::vector<std::string> shown;
        for (const auto& item : r.snap().transcript) {
            CHECK(item.text.find("WIRE-ONLY") == std::string::npos);
            if (item.kind != SessionSnapshot::TranscriptItem::Kind::Bus) continue;
            CHECK(item.turn == turn && !item.peer);
            shown.push_back(item.text);
        }
        CHECK(shown == display);
    };
    for (int cut = 0; cut != 2; ++cut) {
        if (cut != 0) r.mem.kill();
        r.mgr.reset();
        r.store.reset();
        r.mem.clean_reboot();
        CHECK(st::Store::open(r.mem, "crossings", st::OpenOptions{}, r.store).is_ok());
        CHECK(DriverSessionManager::open(*r.store, r.faulty, "srv1", "/srv", r.mgr).is_ok());
        CHECK(r.mgr->has_queued_bus_attempt(42));
        check_display();
    }
    r.mgr->set_admin_authority([](const std::string&) { return true; });
    CHECK(r.mgr->poll_session("s", 0, 2010).is_ok());
    CHECK(r.mgr->poll_session("s", 0, 2020).is_ok());
    if (r.snap().open_turn_is_wake) r.out(kResult, 2030);
    CHECK(r.count(kFirstWaitingPrompt) == 1 && r.count("WIRE-ONLY") == 0);
    r.out(kResult, 2040);
    r.out(kResult, 2050);
    r.out(kResult, 2060);
    CHECK(r.count("WIRE-ONLY") == 1 && r.count(kLaterQueuedPrompt) == 1);
    check_display();
}

void a_refused_bus_display_checkpoint_has_one_owner_after_a_cut() {
    Rig r(Harness::Claude);
    submit_prompt_behind_claudes_own_turn(r);
    constexpr BusGive give{17, 42};
    constexpr auto wire = "WAITING-PEER-DISPLAY-REFUSED";
    unsigned commits = 0;
    const auto watcher = r.store->watch({}, [&](const st::WatchBatch&) {
        if (++commits == 1) r.mem.refuse_next_commit = true;
    });
    using Failure = DriverSessionManager::SteerFailure;
    auto failure = Failure::Other;
    const auto result = r.mgr->steer_bus_turn("s", wire, give, std::vector<std::string>{"VISIBLE-MAIL"}, &failure);
    r.store->unwatch(watcher);
    CHECK(commits != 0 && !r.mem.refuse_next_commit && !r.store->failed());
    CHECK(r.count(wire) == 0);

    // This is the response split used by EngineBusWakeSink: failure other than
    // Uncertain offers the delivery again. An already-owned frame must stay out of that retry.
    const bool bus_will_retry = !result.is_ok() && failure != Failure::Uncertain;
    r.mem.kill();
    r.mgr.reset();
    r.store.reset();
    r.mem.clean_reboot();
    CHECK(st::Store::open(r.mem, "crossings", st::OpenOptions{}, r.store).is_ok());
    CHECK(DriverSessionManager::open(*r.store, r.faulty, "srv1", "/srv", r.mgr).is_ok());
    CHECK(!bus_will_retry && r.mgr->has_queued_bus_attempt(give.attempt));
    unsigned display_count = 0;
    for (const auto& item : r.snap().transcript) {
        if (item.kind == SessionSnapshot::TranscriptItem::Kind::Bus && item.text == "VISIBLE-MAIL") ++display_count;
    }
    CHECK(display_count == 1);
}

void a_cut_keeps_the_claim_for_an_ambiguous_deferred_peer_steer() {
    Rig r(Harness::Claude);
    submit_prompt_behind_claudes_own_turn(r);
    constexpr auto mail = "AMBIGUOUS-DEFERRED-PEER-STEER";
    constexpr BusGive give{17, 42};
    CHECK(r.mgr->steer_bus_turn("s", mail, give).is_ok());
    CHECK(r.snap().pending_steers.size() == 1 && r.count(mail) == 0);
    CHECK(r.snap().unwritten_turn_gives == std::vector<std::uint64_t>{give.attempt});

    r.faulty.throw_after_frame_once = mail;
    r.out(kResult, 1600);
    CHECK(r.faulty.throw_after_frame_once.empty() && r.count(mail) == 1);

    // Do not poll exit or give the old driver a chance to acknowledge the steer.
    r.mem.kill();
    r.mgr.reset();
    r.store.reset();
    r.mem.clean_reboot();
    CHECK(st::Store::open(r.mem, "crossings", st::OpenOptions{}, r.store).is_ok());
    CHECK(DriverSessionManager::open(*r.store, r.faulty, "srv1", "/srv", r.mgr).is_ok());
    CHECK(r.mgr->cut_gives("s") == std::vector<std::uint64_t>{give.attempt});
    CHECK(r.mgr->unwritten_cut_gives("s").empty() && !r.mgr->has_queued_bus_attempt(give.attempt));
    CHECK(r.mgr->bus_given(give.bus_session).attempt == give.attempt);
}

void cold_open_distinguishes_held_output_from_a_persons_answer() {
    enum class Cut { Unanswered, Closing, Buffered, Answered, Cancelled };
    for (const auto cut : {Cut::Unanswered, Cut::Closing, Cut::Buffered, Cut::Answered, Cut::Cancelled}) {
        const bool stop_while_closing = cut == Cut::Closing;
        Rig r(Harness::Claude);
        claude_with_a_held_own_turn(r);
        std::uint64_t turn = 0;
        CHECK(r.mgr->submit_prompt("s", kFirstWaitingPrompt, &turn, false, 1500).is_ok() && turn != 0);
        CHECK(r.ai_text().find("HELD-OWN") != std::string::npos);
        if (stop_while_closing) {
            r.faulty.eof_before_exit = true;
            CHECK(r.mgr->poll_session("s", 0, 1600).is_ok());
            CHECK(r.snap().open_turn == turn);
            CHECK(r.mgr->stop_open_turn("s").is_ok());
        } else {
            if (cut == Cut::Buffered) {
                // The mock returns all three lines in one read, before the prompt can be written.
                r.host.enqueue_stdout_all(kResult);
                r.host.enqueue_stdout_all(says("next-own", "ALREADY-BUFFERED"));
                r.out(kResult, 1600);
                CHECK(r.snap().open_turn == turn);
                CHECK(r.ai_text().find("ALREADY-BUFFERED") != std::string::npos);
            } else {
                r.out(kResult, 1600);
                if (cut == Cut::Answered) r.out(says("mine", "A-REAL-ANSWER"), 1610);
            }
        }
        CHECK(r.count(kFirstWaitingPrompt) == (stop_while_closing ? 0u : 1u));
        if (cut == Cut::Cancelled) {
            // The replacement lifts the stop before Claude replies to the interrupt.
            CHECK(r.mgr->blank_slate("s").is_ok());
            CHECK(r.mgr->submit_prompt("s", kLaterQueuedPrompt, nullptr, false, 1620).is_ok());
            CHECK(!r.snap().stopped_by_person && r.snap().stopped_open_turn == turn && r.snap().open_turn == turn);
        }
        for (int restart = 0; restart != 2; ++restart) {
            r.mem.kill();
            r.mgr.reset();
            r.store.reset();
            r.mem.clean_reboot();
            CHECK(st::Store::open(r.mem, "crossings", st::OpenOptions{}, r.store).is_ok());
            CHECK(DriverSessionManager::open(*r.store, r.faulty, "srv1", "/srv", r.mgr).is_ok());
            for (const auto& q : r.snap().queue) CHECK(q.text != kFirstWaitingPrompt);
            std::size_t warnings = 0;
            for (const auto& item : r.snap().transcript) {
                if (item.turn == turn && item.kind == SessionSnapshot::TranscriptItem::Kind::Notice &&
                    item.text.find("could not confirm delivery") != std::string::npos) ++warnings;
            }
            CHECK(warnings == (stop_while_closing || cut == Cut::Answered || cut == Cut::Cancelled ? 0u : 1u));
            if (cut == Cut::Cancelled) {
                CHECK(r.snap().queue.size() == 1 && r.snap().queue.front().text == kLaterQueuedPrompt);
            }
        }
    }
}

// The same crossing while a credits hold keeps the wake: what the own turn said is shown in the turn that crossed it.
void a_prompt_that_crosses_a_held_own_turn_shows_it_first() {
    Rig r(Harness::Claude);
    claude_with_a_held_own_turn(r);
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("s", "the person's prompt", &turn, false, 1500).is_ok());
    CHECK(turn != 0 && r.snap().open_turn == turn);
    CHECK(r.ai_text().find("HELD-OWN") != std::string::npos);
    CHECK(r.mgr->steer_open_turn("s", "and this too", true, nullptr, 1550).is_ok());
    CHECK(r.count("the person's prompt") == 0 && r.count("and this too") == 0);
    r.out(kResult, 1600);
    CHECK(r.snap().open_turn == turn);
    // The prompt, then its steer, in that order.
    CHECK(r.written.size() >= 2 && r.written[r.written.size() - 2].find("the person's prompt") != std::string::npos);
    CHECK(r.written.back().find("and this too") != std::string::npos);
    JsonValue steer;
    CHECK(parse_json(r.written.back(), steer).is_ok());
    r.out(R"({"type":"command_lifecycle","state":"completed","command_uuid":")" + steer.get_str("uuid").value_or("") + R"("})",
          1650);
    r.out(says("mine", "THE-ANSWER"), 1700);
    r.out(kResult, 1800);
    CHECK(r.snap().open_turn == 0);
    std::printf("  PASS a_prompt_that_crosses_a_held_own_turn_shows_it_first\n");
}

// v1 supervisor.cpp:1142-1194 (queueIntoTurn: each prompt leaves the queue once, and the turn is not stopped for it): the
// person's empty Enter while the open turn's own prompt still waits for Claude's own turn to end. The prompt is sent,
// and what was queued is given once, joined, as the turn after it; child agents or none.
void an_empty_enter_before_the_prompt_is_written_loses_nothing() {
    for (const bool agents : {false, true}) {
        Rig r(Harness::Claude);
        claude_with_a_held_own_turn(r);
        if (agents) r.out(R"({"type":"system","subtype":"task_started","task_id":"bg2","run_id":"r2","task_type":"local_agent","is_backgrounded":true,"description":"more"})", 1450);
        CHECK(r.mgr->submit_prompt("s", "first-prompt", nullptr, false, 1500).is_ok());
        const std::uint64_t turn = r.snap().open_turn;
        CHECK(turn != 0 && r.count("first-prompt") == 0);
        CHECK(r.mgr->submit_prompt("s", "second-prompt", nullptr, false, 1510).is_ok());
        CHECK(r.mgr->submit_prompt("s", "third-prompt", nullptr, false, 1520).is_ok());
        const std::size_t stops = r.count("interrupt");
        CHECK(r.mgr->take_queue("s", "\n\n", 1530).is_ok());
        CHECK(r.count("interrupt") == stops && r.mgr->joins_next_take("s") && r.snap().pending_steers.empty());
        r.out(kResult, 1600);  // the own turn's result
        CHECK(r.snap().open_turn == turn && r.count("first-prompt") == 1 && r.count("second-prompt") == 0);
        r.out(kResult, 1700);  // the prompt's own
        CHECK(r.snap().open_turn == turn + 1 && r.snap().queue.empty());
        CHECK(r.count(R"(second-prompt\n\nthird-prompt)") == 1);
        r.out(kResult, 1800);
        CHECK(r.snap().open_turn == 0 && r.count("first-prompt") == 1 && r.count("second-prompt") == 1);
    }
    std::printf("  PASS an_empty_enter_before_the_prompt_is_written_loses_nothing\n");
}

// Another AI's message given back at a rate limit's end, and a driver that then exits idle: when the provider's stated
// wait has passed, a poll starts a driver for it. The bus counts it as given and gives it no second time.
void what_a_rate_limit_left_goes_after_its_wait() {
    Rig r(Harness::Claude);
    r.mgr->set_login_gate([](const SessionConfig&, std::string&) { return DriverSessionManager::StartAnswer::Ready; });
    CHECK(r.mgr->submit_prompt("s", "work", nullptr, false, 1000).is_ok());
    CHECK(r.mgr->steer_open_turn("s", "OTHER-AIS-WORDS", false, nullptr, 1100).is_ok());
    r.out(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"overage_window","resetsAt":4000}})",
          1200);
    const std::string failed = R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"rate limited"})";
    r.out(failed, 1210);
    r.out(failed, 1220);
    CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1 && r.snap().queue[0].is_peer);
    r.host.exit_all(0);
    for (std::uint64_t t = 1300; t < 1305; ++t) (void)r.mgr->poll_session("s", 0, t);
    const int spawns = r.faulty.spawn_tries;
    const std::size_t given = r.count("OTHER-AIS-WORDS");
    for (std::uint64_t t = 0; t < 5; ++t) (void)r.mgr->poll_session("s", 0, 4000 * 1000ULL + t);
    CHECK(r.faulty.spawn_tries == spawns + 1 && r.snap().open_turn != 0 && r.snap().queue.empty());
    CHECK(r.count("OTHER-AIS-WORDS") == given + 1);
    std::printf("  PASS what_a_rate_limit_left_goes_after_its_wait\n");
}

// v1 driver.ts:2462 (t.stopping): a stop before the prompt was written: it is never sent, and the own turn's result
// ends the open turn.
void a_stop_before_the_prompt_is_written_ends_the_turn() {
    {
        Rig r(Harness::Claude);
        claude_with_a_held_own_turn(r);
        CHECK(r.mgr->submit_prompt("s", "never sent", nullptr, false, 1500).is_ok());
        CHECK(r.snap().open_turn != 0);
        const std::size_t stops = r.count("interrupt");
        CHECK(r.mgr->blank_slate("s").is_ok());
        CHECK(r.count("interrupt") == stops + 1);
        r.out(R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"interrupted"})", 1600);
        CHECK(r.snap().open_turn == 0 && r.snap().stopped_by_person);
        CHECK(r.count("never sent") == 0);
        CHECK(r.mgr->upgrade_work("s").empty());
        CHECK(r.mgr->submit_prompt("s", "the next", nullptr, false, 1700).is_ok());
        CHECK(r.count("the next") == 1);
        r.out(says("mine", "THE-ANSWER"), 1800);
        r.out(kResult, 1900);
        CHECK(r.snap().open_turn == 0 && r.ai_text().find("THE-ANSWER") != std::string::npos);
    }
    std::printf("  PASS a_stop_before_the_prompt_is_written_ends_the_turn\n");
}

// Two own turns held one after the other: a prompt crosses both, and only its own result ends its turn; at the reset
// both are the wake's one turn, which the last result ends.
void two_held_own_turns_end_no_other_turn() {
    for (const bool second_runs : {true, false}) {
        Rig r(Harness::Claude);
        claude_with_a_held_own_turn(r);
        r.out(kResult, 1410);
        CHECK(r.mgr->upgrade_work("s").empty());  // ended, and only its wake waits: no work
        r.out(says("own2", "SECOND-OWN"), 1420);
        CHECK(!r.mgr->upgrade_work("s").empty());
        if (!second_runs) r.out(kResult, 1430);
        std::uint64_t turn = 0;
        CHECK(r.mgr->submit_prompt("s", "the person's prompt", &turn, false, 1500).is_ok());
        CHECK(r.snap().open_turn == turn);
        CHECK(r.count("the person's prompt") == (second_runs ? 0u : 1u));
        if (second_runs) r.out(kResult, 1510);
        CHECK(r.snap().open_turn == turn && r.count("the person's prompt") == 1);
        CHECK(r.ai_text().find("HELD-OWN") != std::string::npos && r.ai_text().find("SECOND-OWN") != std::string::npos);
        r.out(says("mine", "THE-ANSWER"), 1600);
        r.out(kResult, 1700);
        CHECK(r.snap().open_turn == 0);

        Rig q(Harness::Claude);
        claude_with_a_held_own_turn(q);
        q.out(kResult, 1410);
        q.out(says("own2", "SECOND-OWN"), 1420);
        if (!second_runs) q.out(kResult, 1430);
        // The provider's stated wait ends: the next poll adopts what was held.
        CHECK(q.mgr->poll_session("s", 0, 4000 * 1000ULL).is_ok());
        CHECK((q.snap().open_turn != 0) == second_runs);
        if (second_runs) q.out(kResult, 4000 * 1000ULL + 1);
        CHECK(q.snap().open_turn == 0);
        CHECK(q.ai_text().find("HELD-OWN") != std::string::npos && q.ai_text().find("SECOND-OWN") != std::string::npos);
        CHECK(q.mgr->submit_prompt("s", "after", nullptr, false, 4000 * 1000ULL + 2).is_ok());
        CHECK(q.count("after") == 1);
    }
    std::printf("  PASS two_held_own_turns_end_no_other_turn\n");
}

// A stop forgets an own turn that ended while its wake was held: an upgrade asked then finds no work, and the next
// prompt opens at once.
void a_stop_forgets_a_finished_own_turn() {
    Rig r(Harness::Claude);
    claude_with_a_held_own_turn(r);
    r.out(kResult, 1410);
    CHECK(r.mgr->blank_slate("s").is_ok());
    CHECK(r.mgr->upgrade_work("s").empty() && r.snap().held_wake.empty());
    CHECK(r.mgr->submit_prompt("s", "go", nullptr, false, 1500).is_ok());
    CHECK(r.count("go") >= 1 && r.ai_text().find("HELD-OWN") == std::string::npos);
    r.out(kResult, 1600);
    CHECK(r.snap().open_turn == 0);
    std::printf("  PASS a_stop_forgets_a_finished_own_turn\n");
}

constexpr const char* kRequesting = R"({"type":"system","subtype":"status","status":"requesting"})";

// v1 supervisor.cpp:1860-1876: the driver an upgrade ends takes the wake it held with it, but the "go on" the limit owes
// for the turn it cut stays owed, and goes at the reset: since 28 December 2026 it is that turn's request.
void an_upgrade_keeps_the_limits_go_on() {
    Rig r(Harness::Claude);
    CHECK(r.mgr->submit_prompt("s", "start a background agent", nullptr, false, 1000).is_ok());
    r.out(kBgStart, 1100);
    r.out(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","resetsAt":4000}})",
          1200);
    r.out(R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"You've hit your limit"})", 1210);
    CHECK(r.snap().open_turn == 0 && r.snap().credits.out() && r.snap().queue.size() == 1);
    r.out(kBgEnd, 1300);
    r.out(says("own", "OWN"), 1400);
    r.out(kResult, 1410);
    CHECK(!r.snap().held_wake.empty());
    CHECK(r.mgr->upgrade_work("s").empty());
    CHECK(r.mgr->stop_idle_for_upgrade("s", 1500).is_ok());
    r.host.exit_all(0);
    (void)r.mgr->poll_session("s", 0, 1501);
    (void)r.mgr->poll_session("s", 0, 1900);
    CHECK(!r.snap().driver_alive && r.snap().queue.size() == 1 && r.snap().held_wake.empty());
    bool woke = false;
    CHECK(r.mgr->check_session_credit_reset("s", 4000 * 1000ULL, woke).is_ok());
    CHECK(woke && r.snap().open_turn != 0 && !r.snap().open_turn_is_wake && r.count("Continue the unfinished request below") == 1);
    std::printf("  PASS an_upgrade_keeps_the_limits_go_on\n");
}

// A limit that ends a turn Claude began by itself, with the person's words written into it and not taken: they are theirs
// to send again, once, and the AI is told to go on.
void a_limit_in_an_own_turn_gives_words_back_once() {
    Rig r(Harness::Claude);
    claude_at_rest_with_a_result(r);
    r.out(kBgEnd, 1300);
    r.out(says("own", "OWN"), 1500);
    CHECK(r.snap().open_turn != 0);
    CHECK(r.mgr->submit_prompt("s", "TYPED-MEANWHILE", nullptr, false, 1510).is_ok() && r.snap().queue.size() == 1);
    CHECK(r.mgr->take_queue("s", "\n\n", 1520).is_ok() && r.snap().queue.empty());
    r.out(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour"}})", 1530);
    r.out(R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"You've hit your limit"})", 1540);
    const auto& queue = r.snap().queue;
    CHECK(r.snap().open_turn == 0 && !queue.empty() && queue.front().unfinished && queue.front().is_wake);
    CHECK(std::count_if(queue.begin(), queue.end(), [](const auto& p) { return p.text == "TYPED-MEANWHILE"; }) == 1);
    std::printf("  PASS a_limit_in_an_own_turn_gives_words_back_once\n");
}

// Another AI's message opened behind a turn of Claude's own is not lost while its line waits: a stop and the
// driver's end put it back, and it is written once.
void another_ais_unsent_prompt_goes_back() {
    for (const int how : {0, 1, 2}) {
        // Its throttle ends before the poll that would adopt the own turn.
        Rig q(Harness::Claude);
        claude_with_a_held_own_turn(q);
        CHECK(q.mgr->submit_prompt("s", "ANOTHER-AIS-MAIL", nullptr, true, 4000 * 1000ULL).is_ok());
        CHECK(q.snap().open_turn_is_peer && q.count("ANOTHER-AIS-MAIL") == 0);
        if (how == 0) CHECK(q.mgr->blank_slate("s").is_ok());
        if (how == 1) {  // but a /clear leaves nothing that waited
            CHECK(q.mgr->clear_session_context("s").is_ok());
            CHECK(q.snap().queue.empty() && q.count("ANOTHER-AIS-MAIL") == 0);
            continue;
        }
        if (how == 2) CHECK(q.mgr->handle_driver_crash("s", "it went").is_ok());
        CHECK(q.snap().queue.size() == 1 && q.snap().queue.front().is_peer &&
              q.snap().queue.front().text == "ANOTHER-AIS-MAIL");
        CHECK(q.count("ANOTHER-AIS-MAIL") == 0);
    }
    std::printf("  PASS another_ais_unsent_prompt_goes_back\n");
}

// v1 Hub::serveGoals, driver.ts:1966: a /goal while the open turn's own prompt still waits for Claude's own turn to end
// goes once, after that prompt.
void a_goal_before_the_prompt_is_written_goes_once() {
    Rig r(Harness::Claude);
    claude_with_a_held_own_turn(r);
    CHECK(r.mgr->submit_prompt("s", "first-prompt", nullptr, false, 1500).is_ok());
    const std::uint64_t turn = r.snap().open_turn;
    CHECK(turn != 0 && r.count("first-prompt") == 0);
    CHECK(r.mgr->set_goal("s", "win", 300'000, 1510).is_ok());
    CHECK(r.snap().pending_steers.empty() && r.snap().queue.size() == 1 && r.count("/goal win") == 0);
    r.out(kResult, 1600);  // the own turn's result
    CHECK(r.snap().open_turn == turn && r.count("first-prompt") == 1 && r.count("/goal win") == 0);
    r.out(kResult, 1700);  // the prompt's own
    CHECK(r.snap().open_turn == turn + 1 && r.count("/goal win") == 1);
    r.out(kResult, 1800);
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty() && r.count("/goal win") == 1);
    std::printf("  PASS a_goal_before_the_prompt_is_written_goes_once\n");
}

// The summary goes with a prompt that waits for Claude's own turn to end: what Claude says of that turn meanwhile is no answer
// to it, and a stop or an end of the driver before it was written loses nothing.
void an_unwritten_prompt_settles_no_summary() {
    for (const bool stopped : {false, true}) {
        Rig r(Harness::Claude);
        CHECK(r.mgr->submit_prompt("s", "first words", nullptr, false, 900).is_ok());
        r.out(kResult, 910);
        DriverSessionManager::Compacted done{};
        CHECK(r.mgr->compact_session("s", 920, done).is_ok() && done == DriverSessionManager::Compacted::Done);
        // The goal's line has no summary, so it is owed still when Claude begins a turn by itself.
        CHECK(r.mgr->set_goal("s", "win", 300'000, 930).is_ok());
        r.out(kBgStart, 940);
        r.out(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"overage_window","resetsAt":4000}})", 950);
        r.out(R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"rate limited"})", 960);
        r.out(kBgEnd, 1300);
        r.out(says("own", "HELD-OWN"), 1400);
        CHECK(r.snap().open_turn == 0 && !r.snap().held_wake.empty() && r.snap().summary_owed);
        CHECK(r.mgr->submit_prompt("s", "next", nullptr, false, 1500).is_ok());
        r.out(says("own2", "MORE-OWN"), 1550);
        CHECK(r.ai_text().find("HELD-OWN") != std::string::npos && r.count("next") == 0);
        CHECK(r.snap().summary_owed && !r.snap().summary_text.empty());
        if (stopped) {
            CHECK(r.mgr->blank_slate("s").is_ok());
            r.out(R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"interrupted"})", 1600);
            CHECK(r.count("fresh harness session") == 0 && r.snap().summary_owed);
            CHECK(r.mgr->submit_prompt("s", "after", nullptr, false, 1700).is_ok());
        } else {
            r.out(kResult, 1600);
        }
        CHECK(r.count("fresh harness session") == 1 && r.snap().summary_owed);
        r.out(says("mine", "THE-ANSWER"), 1800);
        CHECK(!r.snap().summary_owed && r.snap().summary_text.empty());
    }
    std::printf("  PASS an_unwritten_prompt_settles_no_summary\n");
}

void a_turn_that_carried_nothing_settles_no_summary() {
    Rig r(Harness::Claude);
    CHECK(r.mgr->submit_prompt("s", "first words", nullptr, false, 1000).is_ok());
    r.out(kResult, 1100);
    DriverSessionManager::Compacted done{};
    CHECK(r.mgr->compact_session("s", 1200, done).is_ok() && done == DriverSessionManager::Compacted::Done);
    CHECK(r.snap().summary_owed);
    // The goal's own line has none of it; nor has the turn Claude then begins by itself, which nexus writes nothing.
    CHECK(r.mgr->set_goal("s", "win", 300'000, 1300).is_ok());
    CHECK(r.snap().open_turn != 0 && r.count("fresh harness session") == 0);
    r.out(says("goal", "ON-IT"), 1350);
    r.out(kBgStart, 1400);
    r.out(kResult, 1500);
    CHECK(r.snap().open_turn == 0 && r.snap().summary_owed);
    r.out(kBgEnd, 1600);
    r.out(says("own", "FOUND"), 1700);
    CHECK(r.snap().open_turn != 0);
    r.out(kResult, 1800);
    CHECK(r.snap().open_turn == 0 && r.snap().summary_owed);
    CHECK(r.mgr->submit_prompt("s", "next", nullptr, false, 1900).is_ok());
    CHECK(r.count("fresh harness session") == 1 && r.snap().summary_owed);
    r.out(says("next", "I-KNOW"), 2000);
    CHECK(!r.snap().summary_owed && r.snap().summary_text.empty());     // from its first word on: the AI has it
    std::printf("  PASS a_turn_that_carried_nothing_settles_no_summary\n");
}

void a_closed_session_keeps_no_unsent_mail() {
    Rig r(Harness::Claude);
    SessionConfig other = r.snap().config;
    other.session_id = "t";
    CHECK(r.mgr->create_or_update_session(other).is_ok());
    CHECK(r.mgr->blank_slate("t").is_ok());  // stopped: what it is handed waits
    claude_with_a_held_own_turn(r);
    CHECK(r.mgr->submit_prompt("s", "ANOTHER-AIS-MAIL", nullptr, true, 4000 * 1000ULL).is_ok());
    CHECK(r.snap().open_turn_is_peer && r.count("ANOTHER-AIS-MAIL") == 0);
    CHECK(r.mgr->set_aside_session("s", "Not sent:", "t").is_ok());
    CHECK(r.snap().queue.empty());
    const auto& heir = *r.mgr->session("t");
    CHECK(heir.queue.size() == 1 && heir.queue.front().is_peer && heir.queue.front().text == "ANOTHER-AIS-MAIL");
    std::printf("  PASS a_closed_session_keeps_no_unsent_mail\n");
}

void a_buffered_claude_result_does_not_end_a_deferred_peer_opener() {
    Rig r(Harness::Claude);
    claude_with_a_held_own_turn(r);
    constexpr auto mail = "PEER-OPENER-RELEASED-MID-READ";
    constexpr BusGive give{17, 42};
    constexpr std::uint64_t now = 4000 * 1000ULL;
    bool woke = false;
    CHECK(r.mgr->check_session_credit_reset("s", now, woke).is_ok() && !woke);
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_bus_prompt("s", mail, give, &turn).is_ok());
    CHECK(turn != 0 && r.snap().open_turn == turn && r.snap().open_turn_is_peer);
    CHECK(r.snap().unwritten_turn_gives == std::vector<std::uint64_t>{give.attempt});
    CHECK(r.mgr->submit_prompt("s", kLaterQueuedPrompt, nullptr, false, now + 1).is_ok());
    CHECK(r.count(mail) == 0);

    // The first result releases the opener. The other result was read before
    // the opener was written, so it cannot finish that peer turn.
    r.host.enqueue_stdout_all(kResult);
    r.host.enqueue_stdout_all(says("next-own", "PRE-PEER-WRITE"));
    r.out(kResult, now + 2);
    CHECK(r.count(mail) == 1 && r.count(kLaterQueuedPrompt) == 0);
    CHECK(r.snap().open_turn == turn && r.snap().open_turn_is_peer);
    CHECK(r.snap().turn_gives == std::vector<std::uint64_t>{give.attempt});
    CHECK(r.snap().unwritten_turn_gives.empty());

    r.out(kResult, now + 3);
    CHECK(r.snap().open_turn == turn + 1 && r.count(kLaterQueuedPrompt) == 1);
    CHECK(r.count(mail) == 1);
}

void a_rejected_deferred_peer_frame_keeps_its_attempt() {
    Rig r(Harness::Claude);
    claude_with_a_held_own_turn(r);
    constexpr const char* mail = "PEER-MAIL-BEHIND-CLAUDES-OWN-TURN";
    constexpr BusGive give{17, 42};
    constexpr std::uint64_t now = 4000 * 1000ULL;
    // Advance the manager's clock to the end of the throttle without polling
    // Claude's own turn, which would adopt its wake before the mail arrives.
    bool woke = false;
    CHECK(r.mgr->check_session_credit_reset("s", now, woke).is_ok() && !woke);
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_bus_prompt("s", mail, give, &turn).is_ok());
    CHECK(turn != 0 && r.snap().open_turn == turn && r.snap().open_turn_is_peer);
    CHECK(r.snap().unwritten_turn_gives == std::vector<std::uint64_t>{give.attempt});
    CHECK(r.mgr->bus_given(give.bus_session).attempt == give.attempt && r.count(mail) == 0);

    // Finishing the own turn releases the accepted frame. Reject it before
    // handing any bytes to the mock, so only the durable queue can retry it.
    r.faulty.reject_frame_once = mail;
    r.out(kResult, now + 1);
    CHECK(r.faulty.rejected_frames == 1 && r.count(mail) == 0);
    const auto record = whole_session_record(*r.store, "s");
    SessionSnapshot stored;
    CHECK(record && decode_session_record(record->value, stored).is_ok());
    CHECK(stored.queue.size() == 1 && stored.queue.front().is_peer && stored.queue.front().text == mail);
    CHECK(stored.queue.front().give == give.attempt);
    CHECK(stored.turn_gives.empty() && stored.unwritten_turn_gives.empty());
    CHECK(stored.cut_gives.empty() && stored.unwritten_cut_gives.empty());
    CHECK(r.mgr->bus_given(give.bus_session).attempt == give.attempt);

    r.mgr.reset();
    r.store.reset();
    CHECK(st::Store::open(r.mem, "crossings", st::OpenOptions{}, r.store).is_ok());
    CHECK(DriverSessionManager::open(*r.store, r.faulty, "srv1", "/srv", r.mgr).is_ok());
    r.mgr->set_admin_authority([](const std::string&) { return true; });
    CHECK(r.mgr->has_queued_bus_attempt(give.attempt));
    CHECK(r.mgr->cut_gives("s").empty() && r.mgr->unwritten_cut_gives("s").empty());
    CHECK(r.mgr->poll_session("s", 0, now + 10).is_ok());
    CHECK(r.mgr->poll_session("s", 0, now + 20).is_ok());
    if (r.snap().open_turn_is_wake) r.out(kResult, now + 21);
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(r.snap().open_turn_is_peer && r.snap().turn_gives == std::vector<std::uint64_t>{give.attempt});
    CHECK(r.snap().queue.empty() && r.count(mail) == 1 && r.count("this message is given to you again") == 0);
    r.out(kResult, now + 30);
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty() && r.count(mail) == 1);
    std::printf("  PASS a_rejected_deferred_peer_frame_keeps_its_attempt\n");
}

// A session closed while its opener still waits for Claude's own turn: another AI's message goes to the session that stays,
// under the attempt the bus knows it by, and the person's is said first in "Not sent". The closed one keeps neither, and
// sends nothing when it is loaded again.
void a_closed_session_keeps_no_deferred_prompt() {
    for (const bool person : {false, true}) {
        Rig r(Harness::Claude);
        SessionConfig other = r.snap().config;
        other.session_id = "t";
        CHECK(r.mgr->create_or_update_session(other).is_ok());
        CHECK(r.mgr->blank_slate("t").is_ok());
        claude_with_a_held_own_turn(r);
        constexpr BusGive give{17, 42};
        constexpr std::uint64_t now = 4000 * 1000ULL;
        std::uint64_t turn = 0;
        if (person) {
            CHECK(r.mgr->submit_prompt("s", "BEHIND-IT", &turn, false, now).is_ok());
            CHECK(r.mgr->submit_prompt("s", "AND-AFTER", nullptr, false, now + 1).is_ok());
        } else {
            bool woke = false;
            CHECK(r.mgr->check_session_credit_reset("s", now, woke).is_ok());
            CHECK(r.mgr->submit_bus_prompt("s", "BEHIND-IT", give, &turn).is_ok());
        }
        CHECK(turn != 0 && r.count("BEHIND-IT") == 0);
        CHECK(r.mgr->set_aside_session("s", "Not sent:", "t").is_ok());
        CHECK(r.snap().queue.empty() && !r.snap().deferred_person_prompt && !r.snap().deferred_bus_prompt && r.count("BEHIND-IT") == 0);
        const auto& heir = *r.mgr->session("t");
        CHECK(heir.queue.size() == (person ? 0u : 1u));
        if (!person) {
            CHECK(heir.queue.front().give == give.attempt && r.mgr->has_queued_bus_attempt(give.attempt));
        } else {
            const std::string& said = r.snap().transcript.back().text;
            CHECK(said.find("BEHIND-IT") != std::string::npos && said.find("BEHIND-IT") < said.find("AND-AFTER"));
        }
        // As the store has it, too: both at once, or neither.
        r.mgr.reset();
        CHECK(DriverSessionManager::open(*r.store, r.faulty, "srv1", "/srv", r.mgr).is_ok());
        CHECK(r.snap().queue.empty() && !r.snap().deferred_person_prompt && !r.snap().deferred_bus_prompt);
        CHECK(r.mgr->session("t")->queue.size() == (person ? 0u : 1u));
        if (!person) CHECK(r.mgr->session("t")->queue.front().give == give.attempt);
    }
    std::printf("  PASS a_closed_session_keeps_no_deferred_prompt\n");
}

// A /goal that opened the turn and waits for Claude's own turn is a command still: over a restart of the server, and for an
// empty Enter, which joins no prompt to it.
void a_deferred_goal_goes_again_as_a_command() {
    Rig r(Harness::Claude);
    claude_with_a_held_own_turn(r);
    CHECK(r.mgr->set_goal("s", "win", 300'000, 1500).is_ok());
    CHECK(r.snap().open_turn != 0 && r.count("/goal win") == 0);
    CHECK(r.mgr->submit_prompt("s", "and-then", nullptr, false, 1510).is_ok());
    CHECK(r.mgr->take_queue("s", "\n\n", 1520).is_ok());
    CHECK(r.count("/goal win") == 0 && r.count("and-then") == 0);
    r.mgr.reset();
    CHECK(DriverSessionManager::open(*r.store, r.faulty, "srv1", "/srv", r.mgr).is_ok());
    r.mgr->set_admin_authority([](const std::string&) { return true; });
    for (std::uint64_t now = 4000 * 1000ULL, i = 0; i < 12 && r.count("and-then") == 0; ++i, now += 6000) {
        CHECK(r.mgr->poll_session("s", 0, now).is_ok());
        if (r.snap().open_turn != 0) r.out(kResult, now + 1);
    }
    CHECK(r.count(R"("content":"/goal win")") == 1);
    CHECK(r.count("and-then") == 1);
    std::printf("  PASS a_deferred_goal_goes_again_as_a_command\n");
}

// The same empty Enter with another AI's message as the unwritten prompt: the bus counts it as given, so it is sent.
void an_empty_enter_keeps_another_ais_unsent_prompt() {
    Rig r(Harness::Claude);
    claude_with_a_held_own_turn(r);
    const std::uint64_t now = 4000 * 1000ULL;
    CHECK(r.mgr->submit_prompt("s", "ANOTHER-AIS-MAIL", nullptr, true, now).is_ok());
    const std::uint64_t turn = r.snap().open_turn;
    CHECK(r.snap().open_turn_is_peer && r.count("ANOTHER-AIS-MAIL") == 0);
    CHECK(r.mgr->submit_prompt("s", "mine", nullptr, false, now + 1).is_ok());
    CHECK(r.mgr->take_queue("s", "\n\n", now + 2).is_ok());
    r.out(kResult, now + 3);
    CHECK(r.snap().open_turn == turn && r.count("ANOTHER-AIS-MAIL") == 1);
    r.out(kResult, now + 4);
    CHECK(r.snap().open_turn == turn + 1 && r.count("ANOTHER-AIS-MAIL") == 1 && r.count("\"mine\"") == 1);
    std::printf("  PASS an_empty_enter_keeps_another_ais_unsent_prompt\n");
}

// v1 supervisor.cpp:1197, 1416 (Phase::Stopping, which both kinds of stop set): a limit that ends the turn the empty
// Enter stopped marks nothing, and the joined prompt opens at once.
void an_empty_enters_stop_owes_no_limit_either() {
    Rig r(Harness::Mock);
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("s", "work", &turn, false, 1000).is_ok());
    CHECK(r.mgr->submit_prompt("s", "and-this", nullptr, false, 1100).is_ok());
    CHECK(r.mgr->take_queue("s", "\n\n", 1150).is_ok());
    CHECK(r.mgr->joins_next_take("s"));
    proto::Error e;
    e.cause = "limit";
    e.turn = turn;
    e.code = proto::ErrorCode::UsageLimit;
    e.resets_at = 4000;
    r.out(proto::encode_driver_message(e), 1200);
    CHECK(!r.snap().credits.out() && !r.snap().wake_pending && !r.snap().driver_down);
    CHECK(r.snap().open_turn == turn + 1 && r.count("and-this") == 1);
    std::printf("  PASS an_empty_enters_stop_owes_no_limit_either\n");
}

// A model put back to the default ends an idle driver at the next turn; one in a turn of its own is not idle.
void a_setting_never_ends_claudes_own_turn() {
    for (const bool finished : {false, true}) {
        Rig r(Harness::Claude);
        const bool model = !finished;
        CHECK(r.mgr->set_model_or_effort("s", model, model ? "opus" : "high").is_ok());
        claude_with_a_held_own_turn(r);
        if (finished) r.out(kResult, 1410);
        CHECK(r.mgr->set_model_or_effort("s", model, "").is_ok());
        CHECK(!r.mgr->starts_again_first("s"));
        const int spawns = r.faulty.spawn_tries;
        CHECK(r.mgr->submit_prompt("s", "the person's prompt", nullptr, false, 1500).is_ok());
        CHECK(r.faulty.spawn_tries == spawns && r.ai_text().find("HELD-OWN") != std::string::npos);
        CHECK(r.count("the person's prompt") == (finished ? 1u : 0u));
        if (!finished) r.out(kResult, 1600);
        r.out(kResult, 1700);
        CHECK(r.snap().open_turn == 0 && r.count("the person's prompt") == 1 && r.faulty.spawn_tries == spawns);
        CHECK(r.mgr->starts_again_first("s"));
        (void)r.mgr->submit_prompt("s", "the next", nullptr, false, 1800);
        for (std::uint64_t t = 1801; t < 1805; ++t) (void)r.mgr->poll_session("s", 0, t);
        CHECK(r.faulty.spawn_tries == spawns + 1);  // idle now: the default takes a fresh driver
    }
    std::printf("  PASS a_setting_never_ends_claudes_own_turn\n");
}

void a_setting_waits_for_claudes_background_handover() {
    Rig r(Harness::Claude);
    CHECK(r.mgr->set_model_or_effort("s", true, "opus").is_ok());
    claude_at_rest_with_a_result(r);
    r.out(kBgEnd, 1300);
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 0);
    CHECK(r.mgr->set_model_or_effort("s", true, "").is_ok());
    CHECK(!r.mgr->starts_again_first("s"));
    const auto pid = r.mgr->driver_pid("s");
    CHECK(r.mgr->submit_prompt("s", "take the result", nullptr, false, 1400).is_ok());
    CHECK(r.mgr->driver_pid("s") == pid && r.count("take the result") == 1);
    r.out(says("mine", "THE-RESULT"), 1500);
    r.out(kResult, 1600);
    CHECK(r.ai_text().find("THE-RESULT") != std::string::npos);
    CHECK(r.mgr->starts_again_first("s"));
    std::printf("  PASS a_setting_waits_for_claudes_background_handover\n");
}

// v1 driver.ts take() and syncBusy: a result queued during Claude's own turn is work after it, and one that a request
// took in is none.
void an_upgrade_waits_only_for_results_no_request_took() {
    Rig r(Harness::Claude);
    claude_with_a_held_own_turn(r);
    r.out(R"({"type":"system","subtype":"task_started","task_id":"bg2","run_id":"r2","task_type":"local_agent","is_backgrounded":true,"description":"b"})",
          1405);
    r.out(kRequesting, 1406);
    r.out(R"({"type":"system","subtype":"task_notification","task_id":"bg2","run_id":"r2","status":"completed","summary":"x"})",
          1407);
    r.out(says("own", "MORE"), 1408);
    r.out(kResult, 1410);
    CHECK(!r.mgr->upgrade_work("s").empty());  // Claude begins another turn for it
    r.out(kRequesting, 1411);
    r.out(says("own2", "SECOND"), 1412);
    r.out(kResult, 1413);
    CHECK(r.mgr->upgrade_work("s").empty());

    Rig q(Harness::Claude);
    CHECK(q.mgr->submit_prompt("s", "start a background agent", nullptr, false, 1000).is_ok());
    q.out(kBgStart, 1100);
    q.out(kBgEnd, 1200);
    q.out(kRequesting, 1210);  // the turn's next request takes the result in
    q.out(says("mine", "DONE"), 1220);
    q.out(kResult, 1300);
    CHECK(q.snap().open_turn == 0 && q.mgr->upgrade_work("s").empty());
    std::printf("  PASS an_upgrade_waits_only_for_results_no_request_took\n");
}

// v1 drivers/rpc/nexus_rpc/driver.py:472-503: a steer the harness refuses stays, for the next turn, as whose words it was.
void a_refused_steer_goes_back() {
    Rig r(Harness::Codex);
    CHECK(r.mgr->submit_prompt("s", "hello", nullptr, false, 10).is_ok());
    CHECK(r.mgr->poll_session("s", 0, 11).is_ok());
    r.out(R"({"id":)" + r.id_of("initialize") + R"(,"result":{}})", 12);
    r.out(R"({"id":)" + r.id_of("account/read") + R"(,"result":{"account":{"type":"chatgpt","planType":"plus"}}})", 12);
    r.out(R"({"id":)" + r.id_of("thread/start") + R"(,"result":{"thread":{"id":"th"}}})", 13);
    r.out(R"({"method":"turn/started","params":{"threadId":"th","turn":{"id":"t"}}})", 14);
    CHECK(r.snap().open_turn != 0);
    CHECK(r.mgr->steer_open_turn("s", "ANOTHER-AIS-MAIL", false, nullptr, 15).is_ok());
    CHECK(r.mgr->poll_session("s", 0, 16).is_ok());
    CHECK(r.count("ANOTHER-AIS-MAIL") == 0);
    r.out(R"({"id":)" + r.id_of("turn/start") + R"(,"result":{"turn":{"id":"t"}}})", 16);
    CHECK(r.count("ANOTHER-AIS-MAIL") == 1);
    r.out(R"({"id":)" + r.id_of("turn/steer") + R"(,"error":{"code":-32600,"message":"no active turn to steer"}})", 17);
    CHECK(r.snap().open_turn != 0);
    r.out(R"({"method":"turn/completed","params":{"threadId":"th","turn":{"id":"t","status":"completed"}}})", 18);
    CHECK(r.count("ANOTHER-AIS-MAIL") == 2);  // the next turn's prompt
    CHECK(r.snap().open_turn != 0 && r.snap().open_turn_is_peer);
    std::printf("  PASS a_refused_steer_goes_back\n");
}

// A wake kept because its write failed is tried again only after the driver is read and its exit seen.
void a_held_wake_hides_no_exit() {
    Rig r(Harness::Mock);
    CHECK(r.mgr->start_driver("s").is_ok());
    r.faulty.refuse_writes = true;
    r.host.enqueue_stdout_all(proto::encode_driver_message(proto::Wake{"children finished"}));
    (void)r.mgr->poll_session("s", 0, 100);
    CHECK(!r.snap().held_wake.empty());
    r.host.exit_all(1);
    (void)r.mgr->poll_session("s", 0, 101);
    (void)r.mgr->poll_session("s", 0, 1000);
    CHECK(!r.snap().driver_alive);
    std::printf("  PASS a_held_wake_hides_no_exit\n");
}

// v1 src/server/supervisor.cpp:1416 (phase_ != Phase::Stopping): the limit that ends a turn the person stopped marks
// nothing, and the prompt they typed meanwhile goes at once.
void a_stopped_turns_limit_owes_nothing() {
    Rig r(Harness::Mock);
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("s", "work", &turn, false, 1000).is_ok());
    CHECK(r.mgr->blank_slate("s").is_ok());
    CHECK(r.mgr->submit_prompt("s", "never mind that", nullptr, false, 1100).is_ok());
    proto::Error e;
    e.cause = "limit";
    e.turn = turn;
    e.code = proto::ErrorCode::UsageLimit;
    e.resets_at = 4000;
    r.out(proto::encode_driver_message(e), 1200);
    CHECK(!r.snap().credits.out() && !r.snap().wake_pending && !r.snap().driver_down);
    CHECK(r.snap().open_turn != 0 && r.snap().open_turn != turn);
    CHECK(r.count("never mind that") == 1);
    std::printf("  PASS a_stopped_turns_limit_owes_nothing\n");
}

// An error that names no turn while one is open still says the account is out (v1 supervisor.cpp:1360, 1416-1424).
void a_limit_that_names_no_turn_is_the_accounts() {
    Rig r(Harness::Mock);
    CHECK(r.mgr->submit_prompt("s", "work", nullptr, false, 1000).is_ok());
    proto::Error e;
    e.cause = "limit";
    e.code = proto::ErrorCode::UsageLimit;
    e.resets_at = 4000;
    r.out(proto::encode_driver_message(e), 1200);
    CHECK(r.snap().open_turn != 0);
    CHECK(r.snap().credits.out() && r.snap().credits.reset_at() == 4000);
    std::printf("  PASS a_limit_that_names_no_turn_is_the_accounts\n");
}

// v1 driver.ts syncBusy (:1115-1125) and supervisor.h holdsWork: a background result Claude has queued is work.
void an_upgrade_waits_for_the_hand_over() {
    Rig r(Harness::Claude);
    claude_at_rest_with_a_result(r);
    CHECK(!r.mgr->upgrade_work("s").empty());
    r.out(kBgEnd, 1300);
    CHECK(r.snap().child_count == 0 && r.snap().open_turn == 0);
    CHECK(!r.mgr->upgrade_work("s").empty());
    r.out(says("own", "OWN"), 1400);
    CHECK(r.snap().open_turn_is_wake);
    r.out(kResult, 1500);
    CHECK(r.mgr->upgrade_work("s").empty());
    // One that Claude never begins a turn for does not hold an upgrade for ever.
    CHECK(r.mgr->submit_prompt("s", "another", nullptr, false, 2000).is_ok());
    r.out(R"({"type":"system","subtype":"task_started","task_id":"bg2","run_id":"r2","task_type":"local_agent","is_backgrounded":true,"description":"b"})", 2100);
    r.out(kResult, 2200);
    r.out(R"({"type":"system","subtype":"task_notification","task_id":"bg2","run_id":"r2","status":"completed","summary":"x"})", 2300);
    CHECK(!r.mgr->upgrade_work("s").empty());
    CHECK(r.mgr->poll_session("s", 0, 2300 + HarnessAdapter::kHandOverMs).is_ok());
    CHECK(r.mgr->upgrade_work("s").empty());
    std::printf("  PASS an_upgrade_waits_for_the_hand_over\n");
}

// v1 src/server/drivers.cpp:2424-2427: a start that fails before there is a process is a failed start: three, then held.
void starts_that_fail_before_a_process_are_counted() {
    Rig r(Harness::Mock);
    r.faulty.refuse_spawns = true;
    for (int i = 0; i < 3; ++i) CHECK(!r.mgr->start_for_message("s").is_ok());
    CHECK(r.snap().failed_starts == 3 && r.snap().starts_held);
    r.faulty.refuse_spawns = false;
    CHECK(r.mgr->submit_prompt("s", "try again", nullptr, false, 1000).is_ok());  // any prompt tries it again
    CHECK(r.snap().open_turn != 0 && !r.snap().starts_held);
    std::printf("  PASS starts_that_fail_before_a_process_are_counted\n");
}

}  // namespace

int main() {
    a_deferred_person_prompt_survives_power_loss();
    a_cut_steer_stays_after_the_restored_opener(false);
    a_cut_steer_stays_after_the_restored_opener(true);
    a_pending_bus_steer_keeps_its_display(false);
    a_pending_bus_steer_keeps_its_display(true);
    a_refused_write_checkpoint_sends_nothing();
    a_stop_at_rest_leaves_no_own_turn_to_cross();
    an_unwritten_person_prompt_survives_ordered_shutdown();
    an_unwritten_person_steer_survives_shutdown(false);
    an_unwritten_person_steer_survives_shutdown(true);
    an_unwritten_goal_survives_shutdown_as_a_command();
    nothing_rides_on_a_line_that_waits();
    an_unwritten_person_prompt_survives_driver_exit();
    a_refused_bus_display_checkpoint_has_one_owner_after_a_cut();
    a_cut_keeps_the_claim_for_an_ambiguous_deferred_peer_steer();
    cold_open_distinguishes_held_output_from_a_persons_answer();
    a_prompt_that_crosses_a_held_own_turn_shows_it_first();
    what_a_rate_limit_left_goes_after_its_wait();
    an_empty_enter_before_the_prompt_is_written_loses_nothing();
    a_stop_before_the_prompt_is_written_ends_the_turn();
    two_held_own_turns_end_no_other_turn();
    a_stop_forgets_a_finished_own_turn();
    an_upgrade_keeps_the_limits_go_on();
    a_limit_in_an_own_turn_gives_words_back_once();
    another_ais_unsent_prompt_goes_back();
    a_buffered_claude_result_does_not_end_a_deferred_peer_opener();
    a_rejected_deferred_peer_frame_keeps_its_attempt();
    an_empty_enter_keeps_another_ais_unsent_prompt();
    a_goal_before_the_prompt_is_written_goes_once();
    a_turn_that_carried_nothing_settles_no_summary();
    an_unwritten_prompt_settles_no_summary();
    a_closed_session_keeps_no_unsent_mail();
    a_closed_session_keeps_no_deferred_prompt();
    a_deferred_goal_goes_again_as_a_command();
    an_empty_enters_stop_owes_no_limit_either();
    a_setting_never_ends_claudes_own_turn();
    a_setting_waits_for_claudes_background_handover();
    an_upgrade_waits_only_for_results_no_request_took();
    a_refused_steer_goes_back();
    a_held_wake_hides_no_exit();
    a_stopped_turns_limit_owes_nothing();
    a_limit_that_names_no_turn_is_the_accounts();
    an_upgrade_waits_for_the_hand_over();
    starts_that_fail_before_a_process_are_counted();
    std::printf("app_drivers_crossings: %d checks passed\n", g_checks);
    return 0;
}
