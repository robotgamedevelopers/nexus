// Muse's host-command admission in v2 (this task): when Muse's sub-agents fill
// her command slots, Muse refuses the next call with her retryable `overloaded`
// (-32001) / `backpressured` (-32031) error, or in words "host command admission
// capacity N is exhausted". v1 waits and sends the call again (commit 6f134f9c4:
// drivers/rpc/nexus_rpc/driver.py: ADMISSION_WAITS (0.25, 0.5, 1.0, 2.0, 5.0,
// the last repeated, pacing only, no count of tries), harness_busy,
// admission_wait, _Busy/busy_words, sweep_due/ADMISSION_REDECIDE_SECONDS,
// Turn.steer_busy; tests in drivers/rpc/test_muse_admission.py). v2 has nothing
// for it: the refusal fails the turn (or is held as refused), and on 2026-12-20
// that cost sub-agents' work.
//
// These tests pin v1's behavior through the existing v2 APIs only, so they
// compile against the base and fail on it (red by construction): a refused
// turn/start is sent again until admitted, never an error; a refused steer is
// offered again, never held as refused; a refused decide is decided again
// within 2 s; a refused session/setModel is sent again. The fix keeps its logic
// in app/drivers/muse_admission.h and touches the adapters at the thinnest
// seam. Mock processes only: no real time, sockets or network.
#include "adapters.h"
#include "agent_requests.h"
#include "muse_admission.h"
#include "muse_answers.h"
#include "sessions.h"

#include "store/fs.h"
#include "store/store.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace ar = nexus::app::drivers::agent_requests;
namespace st = nexus::app::store;
namespace fs = std::filesystem;

#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #x); \
            std::exit(1);                                                      \
        }                                                                      \
    } while (0)

// v1 test_muse_admission.py's FULL, FULL_WORDS and BACKPRESSURED.
std::string busy_full() {
    return R"("code":-32001,"message":"host command admission capacity 4 is exhausted",)"
           R"("data":{"kind":"overloaded"})";
}
std::string busy_words_only() {
    return R"("code":-32000,"message":"host command admission capacity 4 is exhausted")";
}
std::string busy_backpressure() {
    return R"("code":-32031,"message":"backpressured","data":{"kind":"backpressured"})";
}
std::string busy_error(const std::string& id_dump, const std::string& body) {
    return R"({"jsonrpc":"2.0","id":)" + id_dump + R"(,"error":{)" + body + "}}";
}

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<JsonValue> written;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::uint64_t now = 1765000000000ULL;

    explicit Rig(const std::string& tag, const std::string& model = "") {
        host.set_reply_handler([this](std::string_view line) {
            JsonValue v;
            CHECK(parse_json(line, v).is_ok());
            written.push_back(v);
            // The boot answers; a call of the turn is answered by hand, so a
            // refusal can be replayed however many times the test needs.
            return muse_answers::at_start(line, "root", "model-a");
        });
        CHECK(st::Store::open(mem, "muse-admission", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_admin_authority([](const std::string&) { return true; });
        SessionConfig cfg;
        cfg.session_id = "s";
        cfg.ai_name = "ada-" + tag;
        cfg.harness = Harness::Muse;
        cfg.binary = "/bin/driver";
        static int made = 0;
        const fs::path home = fs::current_path() / "muse-admission-homes" / (tag + std::to_string(++made));
        fs::create_directories(home);
        cfg.account_home = home.string();
        cfg.project_dir = home.string();
        cfg.model = model;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    const SessionSnapshot& snap() const { return *mgr->session("s"); }
    void polls(int n = muse_answers::kStartPolls) {
        for (int i = 0; i < n; ++i) (void)mgr->poll_session("s", 0, now += 10);
    }
    void prompt(const char* text) { CHECK(mgr->submit_prompt("s", text, nullptr, false, now += 10).is_ok()); }
    void say(const std::string& line) {
        host.enqueue_stdout_all(line);
        polls(1);
    }
    const JsonValue& last(const std::string& method) const {
        for (auto it = written.rbegin(); it != written.rend(); ++it) {
            if (it->get_str("method") == method) return *it;
        }
        std::fprintf(stderr, "%s was never written\n", method.c_str());
        std::exit(1);
    }
    std::size_t count(const std::string& method) const {
        std::size_t n = 0;
        for (const auto& w : written) n += w.get_str("method") == method ? 1 : 0;
        return n;
    }
    std::string last_id(const std::string& method) const { return last(method).get("id")->dump(); }
    std::set<std::string> command_ids(const std::string& method) const {
        std::set<std::string> out;
        for (const auto& w : written) {
            if (w.get_str("method") != method) continue;
            out.insert(w.get("params")->get_str("commandId").value_or(""));
        }
        return out;
    }
};

void open_turn(Rig& r, const char* turn_id = "t1") {
    r.prompt("hello");
    r.polls();
    CHECK(r.count("turn/start") == 1);
    r.say(muse_answers::result(r.last_id("turn/start"), std::string(R"({"turnId":")") + turn_id + "\"}"));
    CHECK(r.snap().open_turn != 0);
}

// The 2026-12-20 refusal: turn/start refused while sub-agents hold Muse's
// slots waits and is sent again, with a new commandId, until admitted; the
// turn opens once, never as an error.
void turn_start_runs_once_when_a_slot_frees() {
    Rig r("start");
    r.prompt("hello");
    r.polls();
    CHECK(r.count("turn/start") == 1);
    for (int i = 0; i < 3; ++i) {
        r.say(busy_error(r.last_id("turn/start"), busy_full()));
        r.now += 1000;
        r.polls(1);
    }
    CHECK(r.count("turn/start") == 4);
    CHECK(r.command_ids("turn/start").size() == 4);
    r.say(muse_answers::result(r.last_id("turn/start"), R"({"turnId":"t1"})"));
    CHECK(r.snap().open_turn != 0 && !r.snap().last_turn_errored);
    CHECK(r.count("turn/start") == 4);
}

// v1 test_words_alone_and_backpressure_wait_too: the words with no typed
// detail, and Muse's other retryable admission kind, wait the same way.
void turn_start_words_alone_and_backpressure_wait_too() {
    const std::string bodies[] = {busy_words_only(), busy_backpressure()};
    for (const auto& body : bodies) {
        Rig r("words");
        r.prompt("hello");
        r.polls();
        for (int i = 0; i < 2; ++i) {
            r.say(busy_error(r.last_id("turn/start"), body));
            r.now += 1000;
            r.polls(1);
        }
        CHECK(r.count("turn/start") == 3);
        r.say(muse_answers::result(r.last_id("turn/start"), R"({"turnId":"t1"})"));
        CHECK(r.snap().open_turn != 0 && !r.snap().last_turn_errored);
    }
}

// v1 test_no_count_of_refusals_ends_the_call: however many refusals, the call
// waits them out; the turn never fails and nothing is silent (the waits are
// said, the first and then every sixtieth, in v1's words on the driver log).
void turn_start_wait_never_fails_the_turn() {
    Rig r("many");
    r.prompt("hello");
    r.polls();
    for (int i = 0; i < 70; ++i) {
        r.say(busy_error(r.last_id("turn/start"), busy_full()));
        r.now += 6000;
        r.polls(1);
    }
    CHECK(r.count("turn/start") == 71);
    CHECK(r.command_ids("turn/start").size() == 71);
    CHECK(r.snap().open_turn != 0 && !r.snap().last_turn_errored);
}

// v1's steer path (Turn.steer_busy): a turn/steer Muse could not admit stays
// first in line and is offered again soon, never held back as refused.
void steer_is_offered_again_not_held_refused() {
    Rig r("steer");
    open_turn(r);
    CHECK(r.mgr->steer_open_turn("s", "and this", true, nullptr, r.now += 10).is_ok());
    r.polls(1);
    CHECK(r.count("turn/steer") == 1);
    r.say(busy_error(r.last_id("turn/steer"), busy_full()));
    r.now += 1000;
    r.polls(2);
    CHECK(r.count("turn/steer") == 2);
    CHECK(r.command_ids("turn/steer").size() == 2);
    CHECK(r.mgr->adapter("s")->refused_steers().empty());
    const std::string id = r.last_id("turn/steer");
    r.say(muse_answers::result(id, "{}"));
    r.polls(2);
    CHECK(r.count("turn/steer") == 2);
}

// Another AI's words are never lost, nor shown twice: a refused,
// never-admitted peer prompt goes back to the queue on a stop (a clear and
// the driver's death give it back the same way), and a refused peer steer
// is requeued with what it shows copied over.
void refused_peer_prompt_goes_back_on_stop() {
    Rig r("peer-stop");
    CHECK(r.mgr->submit_prompt("s", "peer says hi", nullptr, true, r.now += 10).is_ok());
    r.polls();
    CHECK(r.count("turn/start") == 1);
    r.say(busy_error(r.last_id("turn/start"), busy_full()));
    CHECK(r.mgr->stop_open_turn("s").is_ok());
    CHECK(r.snap().open_turn == 0 && !r.snap().last_turn_errored);
    CHECK(!r.snap().queue.empty());
    CHECK(r.snap().queue.front().is_peer && r.snap().queue.front().text == "peer says hi");
    r.now += 5000;
    r.polls(3);
    CHECK(r.count("turn/start") == 1);
    CHECK(r.snap().queue.front().is_peer && r.snap().queue.front().text == "peer says hi");
}

// The addressed review point, pinned at the data: the requeued peer steer
// carries bus_shown, so when it later becomes a prompt it is shown once.
void refused_peer_steer_keeps_its_shown() {
    Rig r("peer-steer");
    open_turn(r);
    CHECK(r.mgr
              ->steer_open_turn("s", "peer nudge", false, nullptr, r.now += 10,
                                std::optional<std::vector<std::string>>{std::vector<std::string>{"shown line"}})
              .is_ok());
    r.polls(1);
    CHECK(r.count("turn/steer") == 1);
    r.say(busy_error(r.last_id("turn/steer"), busy_full()));
    CHECK(!r.snap().pending_steers.empty());
    const auto& front = r.snap().pending_steers.front();
    CHECK(!front.person && front.text == "peer nudge");
    CHECK(front.bus_shown && *front.bus_shown == std::vector<std::string>{"shown line"});
}

// Two steers refused together never swap: v1 offered only the oldest
// steer, so the next waits for this one's answer, and a refused one is
// requeued by steer_id. The refused oldest goes again before the second,
// which follows only once the oldest is admitted.
void steers_refused_together_keep_order() {
    Rig r("steer-order");
    open_turn(r);
    CHECK(r.mgr->steer_open_turn("s", "first", true, nullptr, r.now += 10).is_ok());
    CHECK(r.mgr->steer_open_turn("s", "second", true, nullptr, r.now += 10).is_ok());
    r.polls(1);
    CHECK(r.count("turn/steer") == 1);  // one unanswered at a time
    const auto text_of = [](const JsonValue& w) {
        const JsonValue* in = w.get("params") ? w.get("params")->get("input") : nullptr;
        const auto* arr = in ? in->as_array() : nullptr;
        if (!arr || arr->empty()) return std::string();
        return arr->front().get_str("text").value_or("");
    };
    std::vector<std::string> order;
    for (auto it = r.written.rbegin(); it != r.written.rend(); ++it) {
        if (it->get_str("method") == "turn/steer") order.push_back(text_of(*it));
    }
    std::reverse(order.begin(), order.end());
    CHECK(order == std::vector<std::string>{"first"});
    r.say(busy_error(r.last_id("turn/steer"), busy_full()));
    r.now += 1000;
    r.polls(2);
    CHECK(r.count("turn/steer") == 2);  // the refused oldest goes again, not the second
    CHECK(text_of(r.last("turn/steer")) == "first");
    r.say(muse_answers::result(r.last_id("turn/steer"), "{}"));
    r.polls(2);
    CHECK(r.count("turn/steer") == 3);  // admitted at last: the second follows it, in order
    CHECK(text_of(r.last("turn/steer")) == "second");
    CHECK(r.mgr->adapter("s")->refused_steers().empty());
}

// v1's every-other-call path (Rpc._call): a session/setModel Muse could not
// admit waits and is sent again, and the prompt goes at its answer.
void setmodel_waits_then_sends_again() {
    Rig r("model", "model-a");
    r.prompt("one");
    r.polls();
    r.say(muse_answers::result(r.last_id("turn/start"), R"({"turnId":"t1"})"));
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    SessionConfig c = r.snap().config;
    c.model = "model-b";
    CHECK(r.mgr->create_or_update_session(c).is_ok());
    r.host.set_reply_handler([&](std::string_view line) {
        JsonValue v;
        CHECK(parse_json(line, v).is_ok());
        r.written.push_back(v);
        return std::vector<std::string>{};
    });
    r.prompt("two");
    CHECK(r.last("session/setModel").get_str("method") == "session/setModel");
    CHECK(r.snap().open_turn != 0 && r.count("turn/start") == 1);
    r.say(busy_error(r.last_id("session/setModel"), busy_full()));
    r.now += 1000;
    r.polls(2);
    CHECK(r.count("session/setModel") == 2);
    r.say(muse_answers::result(r.last_id("session/setModel"), "{}"));
    r.polls(2);
    CHECK(r.last("turn/start").get("params")->get_str("displayText") == "two");
    r.say(muse_answers::result(r.last_id("turn/start"), R"({"turnId":"t2"})"));
    CHECK(r.snap().open_turn != 0 && !r.snap().last_turn_errored);
}

// Steady refusals back off: each wait paces further out (0.25 s, 0.5 s,
// 1 s, ...), never 4 sends a second for ever.
void setmodel_repeated_refusals_back_off() {
    Rig r("model-backoff", "model-a");
    r.prompt("one");
    r.polls();
    r.say(muse_answers::result(r.last_id("turn/start"), R"({"turnId":"t1"})"));
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    SessionConfig c = r.snap().config;
    c.model = "model-b";
    CHECK(r.mgr->create_or_update_session(c).is_ok());
    r.host.set_reply_handler([&](std::string_view line) {
        JsonValue v;
        CHECK(parse_json(line, v).is_ok());
        r.written.push_back(v);
        return std::vector<std::string>{};
    });
    r.prompt("two");
    CHECK(r.count("session/setModel") == 1);
    r.say(busy_error(r.last_id("session/setModel"), busy_full()));
    // First wait 0.25 s: 0.3 s later it is sent again.
    r.now += 300;
    r.polls(2);
    CHECK(r.count("session/setModel") == 2);
    r.say(busy_error(r.last_id("session/setModel"), busy_full()));
    // Second wait 0.5 s: 0.3 s later nothing is sent; 0.3 s after that it is.
    r.now += 300;
    r.polls(2);
    CHECK(r.count("session/setModel") == 2);
    r.now += 300;
    r.polls(2);
    CHECK(r.count("session/setModel") == 3);
    r.say(busy_error(r.last_id("session/setModel"), busy_full()));
    // Third wait 1 s: 0.6 s later nothing is sent; 0.5 s after that it is.
    r.now += 600;
    r.polls(2);
    CHECK(r.count("session/setModel") == 3);
    r.now += 500;
    r.polls(2);
    CHECK(r.count("session/setModel") == 4);
    r.say(muse_answers::result(r.last_id("session/setModel"), "{}"));
    r.polls(2);
    CHECK(r.last("turn/start").get("params")->get_str("displayText") == "two");
}

const char* const kRoot = "0190a000-0000-7000-8000-00000000r00t";
const std::set<std::string> kServed = {"project_shell", "nexus_bus_send"};

std::string approval_row(const std::string& approval, int stage = 0) {
    return R"({"sessionId":")" + std::string(kRoot) + R"(","approvalId":")" + approval +
           R"(","toolName":"mcp__nexus__nexus_bus_send","rawArgs":"{}",)"
           R"("subject":{"kind":"tool","toolName":"mcp__nexus__nexus_bus_send"},)"
           R"("availableChoices":[{"choiceId":"allow_once","decision":"approved","scope":"once"},)"
           R"({"choiceId":"abort","decision":"abort","scope":"once"}],)"
           R"("currentRequirementId":{"approvalId":")" + approval + R"(","sourceIndex":)" +
           std::to_string(stage) + "}}";
}

// A Muse adapter on the root session with served tools, drained of replies and log.
struct Muse {
    HarnessAdapter a{Harness::Muse};
    std::vector<JsonValue> sent;
    std::vector<std::string> log;

    Muse() {
        a.set_served_tools(kServed);
        std::vector<proto::DriverMessage> ev;
        CHECK(a.feed_vendor_line(R"({"jsonrpc":"2.0","id":1,"result":{"session":{"id":")" + std::string(kRoot) +
                                     R"("}}})",
                                 0, ev, 0).is_ok());
    }
    void drain() {
        for (const auto& reply : a.take_agent_replies()) {
            JsonValue v;
            CHECK(parse_json(reply, v).is_ok());
            sent.push_back(std::move(v));
        }
        for (auto& l : a.take_agent_request_log()) log.push_back(std::move(l));
    }
    void line(const std::string& l, std::uint64_t now) {
        std::vector<proto::DriverMessage> ev;
        CHECK(a.feed_vendor_line(l, 0, ev, now).is_ok());
        drain();
    }
    void tick(std::uint64_t now) {
        a.tick_agent_requests(now);
        drain();
    }
    bool said(std::string_view words) const {
        for (const auto& l : log) {
            if (l.find(words) != std::string::npos) return true;
        }
        return false;
    }
    const JsonValue& last(const std::string& method) const {
        for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
            if (it->get_str("method") == method) return *it;
        }
        std::fprintf(stderr, "%s was never sent\n", method.c_str());
        std::exit(1);
    }
    std::size_t count(const std::string& method) const {
        std::size_t n = 0;
        for (const auto& m : sent) n += m.get_str("method") == method ? 1 : 0;
        return n;
    }
};

// v1's decide path: a decide Muse could not admit is decided again by a sweep
// soon (2 s), not at the next quiet sweep, with a new commandId.
void decide_is_decided_again_soon() {
    Muse m;
    m.line(R"({"jsonrpc":"2.0","id":900,"method":"approval/request","params":)" + approval_row("ap-1") + "}", 0);
    CHECK(m.count("approval/decide") == 1);
    const std::string id = m.last("approval/decide").get("id")->dump();
    const std::string first_command = m.last("approval/decide").get("params")->get_str("commandId").value_or("");
    m.line(busy_error(id, busy_full()), 0);
    m.tick(500);
    CHECK(m.count("approval/listPending") == 0);
    m.tick(2000);
    CHECK(m.count("approval/listPending") == 1);
    const std::string sweep = m.last("approval/listPending").get("id")->dump();
    // The sweep's quotes are strings ("nexus-pending-N"): re-quote for the answer.
    m.line(R"({"jsonrpc":"2.0","id":)" + sweep + R"(,"result":{"sessionId":")" + std::string(kRoot) +
               R"(","approvals":[)" + approval_row("ap-1") + "]}}",
           2000);
    CHECK(m.count("approval/decide") == 2);
    const std::string second_command =
        m.sent.back().get("params")->get_str("commandId").value_or("");
    CHECK(!first_command.empty() && !second_command.empty() && first_command != second_command);
    CHECK(m.said("waits for Muse's admission"));
    CHECK(m.said("decided again in 2 s"));
    CHECK(!m.said("refused approval/decide"));
}

// The turn's own prompt refused: never an error of the turn, said in v1's
// words on the driver log instead.
void start_refusal_is_no_error_of_the_turn() {
    HarnessAdapter a{Harness::Muse};
    a.begin_turn_context(7, "hello", false, false, 0);
    std::vector<proto::DriverMessage> ev;
    CHECK(a.feed_vendor_line(busy_error("7", busy_full()), 1, ev, 0).is_ok());
    CHECK(ev.empty());
    bool said = false;
    for (auto& l : a.take_agent_request_log()) {
        said = said || l.find("turn/start waits for the harness's admission") != std::string::npos;
        said = said || l.find("sent again until admitted") != std::string::npos;
    }
    CHECK(said);
}

// A slot that never frees: the waits keep being said (the first and every
// sixtieth), in v1's words, not in silence.
void start_refusal_kept_being_said() {
    HarnessAdapter a{Harness::Muse};
    a.begin_turn_context(7, "hello", false, false, 0);
    std::uint64_t now = 0;
    for (int i = 0; i < 61; ++i) {
        std::vector<proto::DriverMessage> ev;
        CHECK(a.feed_vendor_line(busy_error("7", busy_full()), 1, ev, now).is_ok());
        CHECK(ev.empty());
        now += 1000;
    }
    bool still = false;
    for (auto& l : a.take_agent_request_log()) {
        still = still || l.find("still waits for the harness's admission after 60 tries") != std::string::npos;
    }
    CHECK(still);
}

// A steer refused: no error, held back nowhere, said in v1's words.
void steer_refusal_is_offered_again() {
    HarnessAdapter a{Harness::Muse};
    a.begin_turn_context(9, "hello", false, false, 0);
    const std::string line = a.encode_steer(11, 1, 3, "root", "and this");
    CHECK(!line.empty());
    std::vector<proto::DriverMessage> ev;
    CHECK(a.feed_vendor_line(busy_error("11", busy_full()), 1, ev, 0).is_ok());
    CHECK(ev.empty());
    CHECK(a.refused_steers().empty());
    bool said = false;
    for (auto& l : a.take_agent_request_log()) {
        said = said || l.find("a steer waits for Muse's admission") != std::string::npos;
    }
    CHECK(said);
}

// A /stop ends the waiting: the refused call does not run then.
void stop_ends_the_wait() {
    Rig r("stop");
    r.prompt("hello");
    r.polls();
    CHECK(r.count("turn/start") == 1);
    r.say(busy_error(r.last_id("turn/start"), busy_full()));
    CHECK(r.mgr->stop_open_turn("s").is_ok());
    CHECK(r.mgr->adapter("s")->muse_admission_waits() == 1);
    // The turn ENDED as stopped, writing no interrupt for a run that never began.
    CHECK(r.snap().open_turn == 0 && !r.snap().last_turn_errored);
    CHECK(r.count("turn/interrupt") == 0);
    r.now += 5000;
    r.polls(3);
    CHECK(r.count("turn/start") == 1);
    CHECK(r.mgr->adapter("s")->muse_admission_waits() == 1);
    CHECK(r.snap().open_turn == 0 && !r.snap().last_turn_errored);
}

// A stop while the start is still unanswered (never refused) ends the unbegun
// turn as stopped too: the late answer, busy or admitted, revives nothing.
void stop_during_unanswered_start_ends_the_turn() {
    Rig r("stop-unanswered");
    r.prompt("hello");
    r.polls();
    CHECK(r.count("turn/start") == 1);
    CHECK(r.mgr->stop_open_turn("s").is_ok());
    CHECK(r.snap().open_turn == 0 && !r.snap().last_turn_errored);
    CHECK(r.count("turn/interrupt") == 0);
    // The busy answer arrives just after the stop: no wait, no resend, no error.
    r.say(busy_error(r.last_id("turn/start"), busy_full()));
    r.now += 5000;
    r.polls(3);
    CHECK(r.count("turn/start") == 1);
    CHECK(r.snap().open_turn == 0 && !r.snap().last_turn_errored);
}

// A stop while session/setModel waits busy ends the turn properly: no
// interrupt when the last answer was busy and nothing is outstanding, and the
// turn is ended, not left to the 45 s deadline.
void stop_during_setmodel_busy_ends_the_turn() {
    Rig r("stop-model", "model-a");
    r.prompt("one");
    r.polls();
    r.say(muse_answers::result(r.last_id("turn/start"), R"({"turnId":"t1"})"));
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    SessionConfig c = r.snap().config;
    c.model = "model-b";
    CHECK(r.mgr->create_or_update_session(c).is_ok());
    r.host.set_reply_handler([&](std::string_view line) {
        JsonValue v;
        CHECK(parse_json(line, v).is_ok());
        r.written.push_back(v);
        return std::vector<std::string>{};
    });
    r.prompt("two");
    CHECK(r.count("session/setModel") == 1);
    r.say(busy_error(r.last_id("session/setModel"), busy_full()));
    CHECK(r.mgr->stop_open_turn("s").is_ok());
    CHECK(r.snap().open_turn == 0 && !r.snap().last_turn_errored);
    CHECK(r.count("turn/interrupt") == 0);
    r.now += 60000;
    r.polls(3);
    CHECK(r.count("session/setModel") == 1);
    CHECK(r.snap().open_turn == 0 && !r.snap().last_turn_errored);
}

// The busy answer arrives just after the stop, for a setModel already out:
// the turn ends as stopped instead of waiting the busy out again.
void setmodel_busy_after_stop_ends_the_turn() {
    Rig r("model-after-stop", "model-a");
    r.prompt("one");
    r.polls();
    r.say(muse_answers::result(r.last_id("turn/start"), R"({"turnId":"t1"})"));
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    SessionConfig c = r.snap().config;
    c.model = "model-b";
    CHECK(r.mgr->create_or_update_session(c).is_ok());
    r.host.set_reply_handler([&](std::string_view line) {
        JsonValue v;
        CHECK(parse_json(line, v).is_ok());
        r.written.push_back(v);
        return std::vector<std::string>{};
    });
    r.prompt("two");
    CHECK(r.count("session/setModel") == 1);
    CHECK(r.mgr->stop_open_turn("s").is_ok());
    r.say(busy_error(r.last_id("session/setModel"), busy_full()));
    r.now += 60000;
    r.polls(3);
    CHECK(r.count("session/setModel") == 1);
    CHECK(r.snap().open_turn == 0 && !r.snap().last_turn_errored);
}

// A clear ends the waiting: the refused call does not run then either.
void clear_ends_the_wait() {
    Rig r("clear");
    r.prompt("hello");
    r.polls();
    CHECK(r.count("turn/start") == 1);
    r.say(busy_error(r.last_id("turn/start"), busy_full()));
    CHECK(r.mgr->blank_slate("s").is_ok());
    CHECK(r.mgr->adapter("s")->muse_admission_waits() == 1);
    // The turn ENDED as stopped, writing no interrupt for a run that never began.
    CHECK(r.snap().open_turn == 0 && !r.snap().last_turn_errored);
    CHECK(r.count("turn/interrupt") == 0);
    r.now += 5000;
    r.polls(3);
    CHECK(r.count("turn/start") == 1);
    CHECK(r.mgr->adapter("s")->muse_admission_waits() == 1);
    CHECK(r.snap().open_turn == 0 && !r.snap().last_turn_errored);
}

// The driver's death ends the waiting: nothing is resent into the dead
// driver, and the next prompt opens a new turn on a new driver, once.
void driver_death_ends_the_wait() {
    Rig r("death");
    r.prompt("hello");
    r.polls();
    r.say(busy_error(r.last_id("turn/start"), busy_full()));
    r.host.exit_all(0);
    r.polls(2);
    r.now += 5000;
    r.polls(2);
    CHECK(r.count("turn/start") == 1);
    r.prompt("again");
    r.polls(12);
    CHECK(r.count("turn/start") == 2);
    // The new driver first runs the recovery turn it owes for the death (the interrupted go-on);
    // the person's prompt opens after it, once, on that driver.
    r.say(muse_answers::result(r.last_id("turn/start"), R"({"turnId":"t9"})"));
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t9","terminal":"completed"}})");
    r.polls(4);
    CHECK(r.count("turn/start") == 3);
    CHECK(r.last("turn/start").get("params")->get_str("displayText") == "again");
}

// A turn Muse starts itself during the wait never closes the waiting
// turn, and the prompt is never lost: while the start is refused the
// turn has not begun, so another turn's completion ends nothing. The
// wait fires on, the start is resent, and the turn opens once.
void own_turn_during_wait_closes_nothing() {
    Rig r("own-wait");
    r.prompt("hello");
    r.polls();
    CHECK(r.count("turn/start") == 1);
    r.say(busy_error(r.last_id("turn/start"), busy_full()));
    // A sub-agent finishes and Muse starts its own turn to deliver the result; it completes.
    r.say(R"({"jsonrpc":"2.0","method":"turn/started","params":{"sessionId":"root","turnId":"own1"}})");
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"own1","terminal":"completed"}})");
    CHECK(r.snap().open_turn != 0 && !r.snap().last_turn_errored);
    r.now += 1000;
    r.polls(2);
    CHECK(r.count("turn/start") == 2);
    r.say(muse_answers::result(r.last_id("turn/start"), R"({"turnId":"t1"})"));
    r.polls(2);
    CHECK(r.snap().open_turn != 0 && !r.snap().last_turn_errored);
    CHECK(r.count("turn/start") == 2);
}

// A server handover during a turn/start wait carries the wait: the
// successor resends the start line with a new commandId, retargeted at its
// own driver number, and the turn opens once, never as an error.
void handover_carries_the_start_wait() {
    Rig r("handover");
    r.prompt("hello");
    r.polls();
    CHECK(r.count("turn/start") == 1);
    r.say(busy_error(r.last_id("turn/start"), busy_full()));
    HandoverProcessState held;
    CHECK(r.mgr->detach_session_for_handover("s", held).is_ok());
    CHECK(r.mgr->reattach_held_driver("s", held, r.now += 10).is_ok());
    r.now += 1000;
    r.polls(2);
    CHECK(r.count("turn/start") == 2);
    CHECK(r.command_ids("turn/start").size() == 2);
    r.say(muse_answers::result(r.last_id("turn/start"), R"({"turnId":"t1"})"));
    r.polls(2);
    CHECK(r.snap().open_turn != 0 && !r.snap().last_turn_errored);
    CHECK(r.count("turn/start") == 2);
}

// A failed resend ends the driver: the wait is already reset when the
// write takes no line, so only kill_and_reap keeps the turn from
// staying open. The exit path cuts the turn with it; nothing is resent.
void failed_start_resend_ends_the_driver() {
    Rig r("resend-fail");
    r.prompt("hello");
    r.polls();
    CHECK(r.count("turn/start") == 1);
    r.say(busy_error(r.last_id("turn/start"), busy_full()));
    r.host.fail_writes = true;
    r.now += 1000;
    r.polls(3);
    CHECK(r.count("turn/start") == 1);
    CHECK(r.host.running() == 0);
    r.host.fail_writes = false;
    r.now += 60000;
    r.polls(3);
    CHECK(r.count("turn/start") == 1);
}

// The same for a session/setModel resend: a write that takes no line
// ends the driver instead of leaving the turn open on a dead request.
void failed_model_resend_ends_the_driver() {
    Rig r("model-resend-fail", "model-a");
    r.prompt("one");
    r.polls();
    r.say(muse_answers::result(r.last_id("turn/start"), R"({"turnId":"t1"})"));
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    SessionConfig c = r.snap().config;
    c.model = "model-b";
    CHECK(r.mgr->create_or_update_session(c).is_ok());
    r.host.set_reply_handler([&](std::string_view line) {
        JsonValue v;
        CHECK(parse_json(line, v).is_ok());
        r.written.push_back(v);
        return std::vector<std::string>{};
    });
    r.prompt("two");
    CHECK(r.count("session/setModel") == 1);
    r.say(busy_error(r.last_id("session/setModel"), busy_full()));
    r.host.fail_writes = true;
    r.now += 1000;
    r.polls(3);
    CHECK(r.count("session/setModel") == 1);
    CHECK(r.host.running() == 0);
}

// An account change on an open waiting turn disturbs nothing: the account is part of
// the launch key (a driver goes on on the login it was started with), so the change is
// refused while the turn is open and the wait stands; the resend still goes to the running
// driver under its old launch. Once the turn ends the change applies, and the new account
// is the next driver's. (v1's setAccount, supervisor.cpp:660-676, sends nothing either way.)
void account_change_keeps_the_wait() {
    Rig r("acct");
    r.prompt("hello");
    r.polls();
    CHECK(r.count("turn/start") == 1);
    r.say(busy_error(r.last_id("turn/start"), busy_full()));
    SessionConfig c = r.snap().config;
    c.account = "other-account";
    CHECK(!r.mgr->create_or_update_session(c).is_ok());
    CHECK(r.snap().config.account != "other-account");
    r.now += 1000;
    r.polls(2);
    CHECK(r.count("turn/start") == 2);
    CHECK(r.command_ids("turn/start").size() == 2);
    r.say(muse_answers::result(r.last_id("turn/start"), R"({"turnId":"t1"})"));
    CHECK(r.snap().open_turn != 0 && !r.snap().last_turn_errored);
    r.say(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":"root","turnId":"t1","terminal":"completed"}})");
    r.polls(2);
    CHECK(r.mgr->create_or_update_session(c).is_ok());
    CHECK(r.snap().config.account == "other-account");
}

// Two sessions on one manager: one waits for admission while the other's
// calls go through, on the same polls. The wait is per session and per call,
// never a global block.
struct Duo {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<JsonValue> written;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::uint64_t now = 1765000000000ULL;
    int a_starts = 0;

    Duo() {
        host.set_reply_handler([this](std::string_view line) {
            JsonValue v;
            CHECK(parse_json(line, v).is_ok());
            written.push_back(v);
            if (v.get_str("method") == "turn/start") {
                const std::string id = v.get("id")->dump();
                const std::string text = v.get("params")->get_str("displayText").value_or("");
                // a's first try finds no slot; its second is admitted. b is admitted at once.
                if (text == "task-a" && ++a_starts == 1) return std::vector<std::string>{busy_error(id, busy_full())};
                if (text == "task-a") return std::vector<std::string>{
                    muse_answers::result(id, R"({"turnId":"ta"})")};
                return std::vector<std::string>{
                    muse_answers::result(id, R"({"turnId":"tb"})")};
            }
            return muse_answers::at_start(line, "root", "model-a");
        });
        CHECK(st::Store::open(mem, "muse-admission-duo", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_admin_authority([](const std::string&) { return true; });
        for (const char* name : {"a", "b"}) {
            SessionConfig cfg;
            cfg.session_id = name;
            cfg.ai_name = std::string("duo-") + name;
            cfg.harness = Harness::Muse;
            cfg.binary = "/bin/driver";
            static int made = 0;
            const fs::path home = fs::current_path() / "muse-admission-duo-homes" / (std::string(name) + std::to_string(++made));
            fs::create_directories(home);
            cfg.account_home = home.string();
            cfg.project_dir = home.string();
            CHECK(mgr->create_or_update_session(cfg).is_ok());
        }
    }
    void polls(int n = muse_answers::kStartPolls) {
        for (int i = 0; i < n; ++i) {
            (void)mgr->poll_session("a", 0, now += 10);
            (void)mgr->poll_session("b", 0, now += 10);
        }
    }
    std::size_t count(const std::string& method, const std::string& display = "") const {
        std::size_t n = 0;
        for (const auto& w : written) {
            if (w.get_str("method") != method) continue;
            if (!display.empty() && w.get("params")->get_str("displayText") != display) continue;
            ++n;
        }
        return n;
    }
};

void sessions_do_not_wait_behind() {
    Duo d;
    CHECK(d.mgr->submit_prompt("a", "task-a", nullptr, false, d.now += 10).is_ok());
    for (int i = 0; i < 100 && d.count("turn/start", "task-a") < 2; ++i) d.polls(1);
    CHECK(d.mgr->submit_prompt("b", "task-b", nullptr, false, d.now += 10).is_ok());
    for (int i = 0; i < 100 && d.mgr->session("b")->open_turn == 0; ++i) d.polls(1);
    // a waited out one refusal and was admitted on its second try; b never waited.
    const auto* a = d.mgr->session("a");
    const auto* b = d.mgr->session("b");
    CHECK(a->open_turn != 0 && b->open_turn != 0);
    CHECK(!a->last_turn_errored && !b->last_turn_errored);
    CHECK(d.count("turn/start", "task-a") == 2);
    CHECK(d.count("turn/start", "task-b") == 1);
    CHECK(d.mgr->adapter("a")->muse_admission_waits() == 1);
    CHECK(d.mgr->adapter("b")->muse_admission_waits() == 0);
    // b's steer goes while a's wait is over: neither session holds the other.
    CHECK(d.mgr->steer_open_turn("b", "extra", true, nullptr, d.now += 10).is_ok());
    d.polls(2);
    CHECK(d.count("turn/steer") == 1);
    CHECK(d.mgr->adapter("b")->refused_steers().empty());
    d.now += 1000;
    d.polls(2);
    CHECK(d.count("turn/start", "task-a") == 2);
    CHECK(d.count("turn/start", "task-b") == 1);
    CHECK(!d.mgr->session("a")->last_turn_errored && !d.mgr->session("b")->last_turn_errored);
}

// Cancelling the expedited decide ends that wait: no sweep goes for it, and
// the normal cadence still decides the pending approval later.
void decide_cancel_ends_the_wait() {
    Muse m;
    m.line(R"({"jsonrpc":"2.0","id":900,"method":"approval/request","params":)" + approval_row("ap-1") + "}", 0);
    CHECK(m.count("approval/decide") == 1);
    m.line(busy_error(m.last("approval/decide").get("id")->dump(), busy_full()), 0);
    CHECK(m.a.muse_approvals().admission_waits() == 1);
    m.a.cancel_muse_admission();
    m.tick(2000);
    CHECK(m.count("approval/listPending") == 0);
    m.tick(30000);
    CHECK(m.count("approval/listPending") == 1);
    const std::string sweep = m.last("approval/listPending").get("id")->dump();
    m.line(R"({"jsonrpc":"2.0","id":)" + sweep + R"(,"result":{"sessionId":")" + std::string(kRoot) +
               R"(","approvals":[)" + approval_row("ap-1") + "]}}",
           30000);
    CHECK(m.count("approval/decide") == 2);
}

// The turn's end is no /stop: a decide refused just before it is still
// decided again within 2 s.
void decide_turn_end_keeps_the_retry() {
    Muse m;
    m.line(R"({"jsonrpc":"2.0","id":900,"method":"approval/request","params":)" + approval_row("ap-1") + "}", 0);
    CHECK(m.count("approval/decide") == 1);
    m.line(busy_error(m.last("approval/decide").get("id")->dump(), busy_full()), 0);
    m.a.set_turn_active(false);
    m.tick(2000);
    CHECK(m.count("approval/listPending") == 1);
}

// Steady refusals never push the retry later: the earliest due time stands.
void decide_steady_refusals_keep_earliest_due() {
    Muse m;
    m.line(R"({"jsonrpc":"2.0","id":900,"method":"approval/request","params":)" + approval_row("ap-1") + "}", 0);
    m.line(R"({"jsonrpc":"2.0","id":901,"method":"approval/request","params":)" + approval_row("ap-2") + "}", 0);
    CHECK(m.count("approval/decide") == 2);
    m.line(busy_error(m.sent[0].get("id")->dump(), busy_full()), 0);
    m.line(busy_error(m.sent[1].get("id")->dump(), busy_full()), 500);
    // The second refusal would push the retry to 2.5 s; the first due (2 s) stands.
    m.tick(2000);
    if (m.count("approval/listPending") != 1)
        std::fprintf(stderr, "steady: listPending=%zu waits=%llu\n", m.count("approval/listPending"),
                     (unsigned long long)m.a.muse_approvals().admission_waits());
    CHECK(m.count("approval/listPending") == 1);
}

// v1's predicate, waits, words and log lines, exactly: the classification
// (driver.py:295-305), the pacing that never gives up (driver.py:317-319),
// the one line of at most 300 characters (driver.py:312-314), and each of
// v1's wait words.
void admission_predicate_words_and_lines() {
    const auto parse = [](std::string_view text) {
        JsonValue v;
        CHECK(parse_json(text, v).is_ok());
        return v;
    };
    const JsonValue full = parse(R"({"code":-32001,"message":"host command admission capacity 4 is exhausted",)"
                                 R"("data":{"kind":"overloaded"}})");
    const JsonValue words_only = parse(R"({"code":-32000,"message":"host command admission capacity 4 is exhausted"})");
    const JsonValue backpressure =
        parse(R"({"code":-32031,"message":"backpressured","data":{"kind":"backpressured"}})");
    const JsonValue code_only = parse(R"({"code":-32001,"message":"x"})");
    CHECK(muse_admission::is_muse_host_busy(full));
    CHECK(muse_admission::is_muse_host_busy(words_only));
    CHECK(muse_admission::is_muse_host_busy(backpressure));
    CHECK(muse_admission::is_muse_host_busy(code_only));
    CHECK(!muse_admission::is_muse_host_busy(parse(R"({"code":-32030,"message":"commandRejected"})")));
    CHECK(!muse_admission::is_muse_host_busy(
        parse(R"({"code":-32001,"message":"host command admission capacity 4 is exhausted",)"
              R"("data":{"kind":"overloaded","retryable":false}})")));
    CHECK(!muse_admission::is_muse_host_busy(parse("null")));
    CHECK(!muse_admission::is_muse_host_busy(parse("{}")));
    CHECK(muse_admission::admission_wait_ms(0) == 250);
    CHECK(muse_admission::admission_wait_ms(1) == 500);
    CHECK(muse_admission::admission_wait_ms(2) == 1000);
    CHECK(muse_admission::admission_wait_ms(3) == 2000);
    CHECK(muse_admission::admission_wait_ms(4) == 5000);
    for (std::uint64_t tries : {5ULL, 60ULL, 100ULL, 1000000ULL}) {
        CHECK(muse_admission::admission_wait_ms(tries) == 5000);
    }
    CHECK(muse_admission::busy_words(full) == "host command admission capacity 4 is exhausted");
    CHECK(muse_admission::busy_words(parse(R"({"message":"a\n b\t\tc"})")) == "a b c");
    CHECK(muse_admission::busy_words(parse("{}")) == "busy");
    CHECK(muse_admission::busy_words(parse(R"({"message":""})")) == "busy");
    {
        const std::string capped = muse_admission::busy_words(parse(R"({"message":")" + std::string(500, 'x') + "\"}"));
        CHECK(capped.size() == 300);
    }
    const char* w = "host command admission capacity 4 is exhausted";
    CHECK(muse_admission::waits_log("muse", "turn/start", w) ==
          "muse: turn/start waits for the harness's admission (Muse: host command admission capacity 4 is "
          "exhausted); sent again until admitted");
    CHECK(muse_admission::still_waits_log("muse", "turn/start", 60) ==
          "muse: turn/start still waits for the harness's admission after 60 tries");
    CHECK(muse_admission::steer_waits_log(w) ==
          "muse: a steer waits for Muse's admission (Muse: host command admission capacity 4 is exhausted); offered "
          "again");
    CHECK(muse_admission::decide_waits_log("ap-1", "tool", w) ==
          "muse: approval/decide for approval ap-1 (tool) waits for Muse's admission (Muse: host command admission "
          "capacity 4 is exhausted); decided again in 2 s");
}

// Other harnesses are unchanged: Muse's admission words from another harness
// are that call's failure, as before.
void other_harnesses_unchanged() {
    HarnessAdapter a{Harness::Claude};
    a.begin_turn_context(7, "hi", false, false, 0);
    std::vector<proto::DriverMessage> ev;
    CHECK(a.feed_vendor_line(busy_error("7", busy_full()), 1, ev, 0).is_ok());
    CHECK(ev.size() == 1 && std::holds_alternative<proto::Error>(ev[0]));
}

}  // namespace

int main() {
#define RUN(call)                       \
    do {                                \
        std::printf("RUN %s\n", #call); \
        std::fflush(stdout);            \
        call;                           \
    } while (0)
    RUN(turn_start_runs_once_when_a_slot_frees());
    RUN(turn_start_words_alone_and_backpressure_wait_too());
    RUN(turn_start_wait_never_fails_the_turn());
    RUN(steer_is_offered_again_not_held_refused());
    RUN(steers_refused_together_keep_order());
    RUN(refused_peer_prompt_goes_back_on_stop());
    RUN(refused_peer_steer_keeps_its_shown());
    RUN(setmodel_waits_then_sends_again());
    RUN(setmodel_repeated_refusals_back_off());
    RUN(decide_is_decided_again_soon());
    RUN(start_refusal_is_no_error_of_the_turn());
    RUN(start_refusal_kept_being_said());
    RUN(steer_refusal_is_offered_again());
    RUN(stop_ends_the_wait());
    RUN(stop_during_unanswered_start_ends_the_turn());
    RUN(stop_during_setmodel_busy_ends_the_turn());
    RUN(setmodel_busy_after_stop_ends_the_turn());
    RUN(clear_ends_the_wait());
    RUN(driver_death_ends_the_wait());
    RUN(failed_start_resend_ends_the_driver());
    RUN(failed_model_resend_ends_the_driver());
    RUN(own_turn_during_wait_closes_nothing());
    RUN(handover_carries_the_start_wait());
    RUN(account_change_keeps_the_wait());
    RUN(sessions_do_not_wait_behind());
    RUN(decide_cancel_ends_the_wait());
    RUN(decide_turn_end_keeps_the_retry());
    RUN(decide_steady_refusals_keep_earliest_due());
    RUN(admission_predicate_words_and_lines());
    RUN(other_harnesses_unchanged());
    std::printf("PASS muse_admission_test\n");
    return 0;
}
