// v1 parity, PORTS row 9 (v1.0.72, main PR #2052): a turn the driver's own code fails is said as its exception —
// "The driver failed the turn: <type>: <message> (at <file>:<line>)" — never as "The harness failed to start or
// returned an invalid or late RPC response", and the driver goes on to its next turn.
//
// Drives v2's home for the row, app/drivers DriverSessionManager (sessions.cpp, the turn error path), with the cases in
// tests/fixtures/v1-parity/row-09/cases.json (see its README for the v1 source lines). Synthetic data, an in-memory
// store and MockProcessHost: no OS processes, no sockets, no real time.
//
// The seam: v1's own test (test_driver.py DriverFailureSaid) makes the turn's start raise inside the driver. Here the
// same moment is the session/prompt write of a Grok turn: the mock harness's write throws a C++ exception from inside
// DriverSessionManager::submit_prompt, which is code of the driver's own (v2 runs the adapter in-process).
//
// Where the cause is read: v2's SessionSnapshot keeps no cause of the error a turn ended in (apply_driver_message
// drops proto::Error::cause), so `who` has nothing to say. The test reads `SessionSnapshot::last_cause` when the port
// adds it (v1: Supervisor::lastCause_, shown by downWhy as "its last turn ended in an error: <cause>"); until then that
// check fails and the stderr check (v1 writes the same sentence to stderr) stands alone. If the port names the field
// otherwise, change has_last_cause below and nothing else.
//
// Expected on v2 at 2542e007f: FAIL (see the row-09 report). Exit 0 all pass, 1 a check failed, 2 the fixture
// could not be read or the bench did not open (common/v1_check.h SETUP, never counted).

#include "sessions.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#define ROW09_CAPTURE_STDERR 1
#else
#define ROW09_CAPTURE_STDERR 0
#endif

#ifndef ROW09_FIXTURE_DIR
#error "ROW09_FIXTURE_DIR must name tests/fixtures/v1-parity/row-09"
#endif

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

void check(bool ok, const std::string& kase, const std::string& what, const std::string& detail = {}) {
    v1p::Case c(kase);
    CHECK_V1(ok, what + (detail.empty() ? "" : " -- " + detail));
}

// --- the cause, where the port keeps it ---------------------------------------------------------------------------

template <typename T, typename = void>
struct has_last_cause : std::false_type {};
template <typename T>
struct has_last_cause<T, std::void_t<decltype(std::declval<const T&>().last_cause)>> : std::true_type {};

template <typename T>
std::optional<std::string> last_cause_of(const T& snap) {
    if constexpr (has_last_cause<T>::value) {
        return std::string(snap.last_cause);
    } else {
        (void)snap;
        return std::nullopt;
    }
}

// --- stderr, where v1 also says it --------------------------------------------------------------------------------

class StderrCapture {
public:
    StderrCapture() {
#if ROW09_CAPTURE_STDERR
        std::fflush(stderr);
        file_ = std::tmpfile();
        saved_ = ::dup(2);
        if (file_ && saved_ >= 0) ::dup2(::fileno(file_), 2);
#endif
    }
    ~StderrCapture() { (void)take(); }
    std::string take() {
        std::string out;
#if ROW09_CAPTURE_STDERR
        if (saved_ < 0 || !file_) return out;
        std::fflush(stderr);
        ::dup2(saved_, 2);
        ::close(saved_);
        saved_ = -1;
        std::rewind(file_);
        char buf[4096];
        std::size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof buf, file_)) > 0) out.append(buf, n);
        std::fclose(file_);
        file_ = nullptr;
        std::fputs(out.c_str(), stderr); // still shown in the test log
#endif
        return out;
    }

private:
#if ROW09_CAPTURE_STDERR
    std::FILE* file_ = nullptr;
    int saved_ = -1;
#endif
};

// --- the sentence -------------------------------------------------------------------------------------------------

// v1 driver_failure's message: whitespace runs to one space, over 300 characters the first 299 and U+2026.
std::string v1_message(const std::string& raw) {
    std::string words;
    std::istringstream in(raw);
    std::string w;
    while (in >> w) {
        if (!words.empty()) words += ' ';
        words += w;
    }
    // Code points, not bytes (UTF-8); fixture messages are ASCII, so a byte cap is exact here.
    if (words.size() > 300) words = words.substr(0, 299) + "\xE2\x80\xA6";
    return words;
}

// "The driver failed the turn: <type>[: <message>] (at <file>:<line>[ in <function>])", file a name, never a path.
bool said_as_v1(const std::string& cause, const std::string& message, std::string& why) {
    const std::string prefix = "The driver failed the turn: ";
    if (cause.rfind(prefix, 0) != 0) {
        why = "does not start with \"" + prefix + "\": " + cause;
        return false;
    }
    std::string rest = cause.substr(prefix.size());
    const std::size_t at = rest.rfind(" (at ");
    if (at == std::string::npos || rest.back() != ')') {
        why = "names no place \"(at <file>:<line>)\": " + cause;
        return false;
    }
    const std::string head = rest.substr(0, at);
    const std::string place = rest.substr(at + 5, rest.size() - at - 6);
    std::string type;
    if (message.empty()) {
        type = head;
    } else {
        const std::string tail = ": " + message;
        if (head.size() <= tail.size() || head.compare(head.size() - tail.size(), tail.size(), tail) != 0) {
            why = "message is not \"" + message + "\" after the type: " + cause;
            return false;
        }
        type = head.substr(0, head.size() - tail.size());
    }
    if (type.empty() || type.find(' ') != std::string::npos) {
        why = "type is empty or not one word: " + cause;
        return false;
    }
    const std::string file_line = place.substr(0, place.find(" in "));
    const std::size_t colon = file_line.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 == file_line.size()) {
        why = "place is not <file>:<line>: " + cause;
        return false;
    }
    for (std::size_t i = colon + 1; i < file_line.size(); ++i) {
        if (file_line[i] < '0' || file_line[i] > '9') {
            why = "line is not a number: " + cause;
            return false;
        }
    }
    if (file_line.substr(0, colon).find_first_of("/\\") != std::string::npos) {
        why = "place is a path, not a file name: " + cause;
        return false;
    }
    if (cause.find("invalid or late") != std::string::npos) {
        why = "said as the harness's: " + cause;
        return false;
    }
    return true;
}

// --- the fixture --------------------------------------------------------------------------------------------------

struct TurnCase {
    std::string id;
    std::string message; // what the driver's exception says
};

struct Fixture {
    std::vector<TurnCase> turns;
    std::string not_json_line;
    std::string not_json_cause;
    std::string who_why_prefix;
};

bool load_fixture(Fixture& fx) {
    std::ifstream in(std::string(ROW09_FIXTURE_DIR) + "/cases.json", std::ios::binary);
    if (!in) return false;
    std::stringstream ss;
    ss << in.rdbuf();
    JsonValue doc;
    if (!parse_json(ss.str(), doc).is_ok() || !doc.is_object()) return false;
    const JsonValue* turns = doc.get("turn_cases");
    if (!turns || !turns->as_array()) return false;
    for (const auto& c : *turns->as_array()) {
        TurnCase tc;
        tc.id = c.get_str("id").value_or("");
        if (const JsonValue* rep = c.get("message_repeat")) {
            const std::string ch = rep->get_str("char").value_or("x");
            tc.message.assign(static_cast<std::size_t>(rep->get_u64("count").value_or(0)), ch.empty() ? 'x' : ch[0]);
        } else {
            tc.message = c.get_str("message").value_or("");
        }
        if (tc.id.empty()) return false;
        fx.turns.push_back(std::move(tc));
    }
    const JsonValue* harness = doc.get("harness_cases");
    if (!harness || !harness->as_array()) return false;
    for (const auto& c : *harness->as_array()) {
        if (c.get_str("id").value_or("") == "not-json-line") {
            fx.not_json_line = c.get_str("harness_line").value_or("");
            fx.not_json_cause = c.get_str("cause").value_or("");
        }
    }
    const JsonValue* seq = doc.get("sequence");
    const JsonValue* who = seq ? seq->get("who_after_error_while_idle") : nullptr;
    if (who) fx.who_why_prefix = who->get_str("why_prefix").value_or("");
    return !fx.turns.empty() && !fx.not_json_line.empty() && !fx.not_json_cause.empty();
}

// --- a Grok session on a mock harness -----------------------------------------------------------------------------

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                         std::vector<int>&) {
    argv.insert(argv.begin(), {"/test/wall-exec", "--"});
    return Status::ok();
}

constexpr const char* kSession = "s-row09";

struct Bench {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::optional<std::string> throw_on_prompt; // the driver's own failure at the turn's start
    std::optional<std::uint64_t> last_prompt_id;
    std::uint64_t now = 1000;

    bool open(const std::string& kase) {
        SETUP(st::Store::open(mem, "/srv/row09-" + kase, st::OpenOptions{}, store).is_ok(), kase + ": store opens");
        host.set_reply_handler([this](std::string_view line) -> std::vector<std::string> {
            JsonValue doc;
            if (!parse_json(line, doc).is_ok() || !doc.is_object()) return {};
            const std::string method = doc.get_str("method").value_or("");
            const std::uint64_t id = doc.get_u64("id").value_or(0);
            if (method == "session/new" || method == "session/load") {
                return {R"({"jsonrpc":"2.0","id":)" + std::to_string(id) + R"(,"result":{"sessionId":"grok-row09"}})"};
            }
            if (method == "session/prompt") {
                if (throw_on_prompt) throw std::runtime_error(*throw_on_prompt);
                last_prompt_id = id;
            }
            return {};
        });
        SETUP(DriverSessionManager::open(*store, host, "g-row09", "/srv/row09", mgr).is_ok() && mgr,
              kase + ": session manager opens");
        mgr->set_wall_wrapper(pass_through_wall);
        SessionConfig cfg;
        cfg.session_id = kSession;
        cfg.ai_name = "fern"; // invented
        cfg.harness = Harness::Grok;
        cfg.binary = "/opt/synthetic/grok";
        cfg.project_dir = "/srv/row09/project";
        // v2 starts Grok only with an isolated account home (app/drivers/wall_spec.cpp) and writes its profiles there
        // at each start (row 1.16, app/drivers/rooms.h): a directory of the test's own, in its working directory.
        cfg.account_home = (std::filesystem::current_path() / ".row09-accounts" / "grok").string();
        SETUP(mgr->create_or_update_session(cfg).is_ok(), kase + ": Grok session is created");
        const Status started = mgr->start_driver(kSession);
        SETUP(started.is_ok(), kase + ": Grok driver starts on the mock harness: " + started.message());
        const Status polled = mgr->poll_session(kSession, 0, ++now);
        SETUP(polled.is_ok(), kase + ": first poll: " + polled.message());
        return true;
    }

    // Submits one prompt; an exception that leaves DriverSessionManager is returned as its what().
    std::optional<std::string> submit(const std::string& prompt, Status& st) {
        // A driver the case before ended is up again, its session open, before the prompt: v2 writes none sooner (row 2.3).
        if (!snap().driver_alive) {
            SETUP(mgr->start_driver(kSession).is_ok(), "the Grok driver starts again");
            SETUP(mgr->poll_session(kSession, 0, ++now).is_ok(), "its session opens");
        }
        try {
            st = mgr->submit_prompt(kSession, prompt, nullptr, false, ++now);
        } catch (const std::exception& e) {
            return std::string(e.what());
        } catch (...) {
            return std::string("(non-std exception)");
        }
        try {
            (void)mgr->poll_session(kSession, 0, ++now);
        } catch (const std::exception& e) {
            return std::string("from poll_session: ") + e.what();
        }
        return std::nullopt;
    }

    const SessionSnapshot& snap() const { return *mgr->session(kSession); }
    bool shown_down() const { return mgr->shown_activity(kSession, now) == SessionActivity::Down; }
    bool shown_idle() const { return mgr->shown_activity(kSession, now) == SessionActivity::Idle; }

    // The harness ends the open turn well (Grok ACP: the prompt's result with a stopReason).
    void finish_turn() {
        if (!last_prompt_id) return;
        host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + std::to_string(*last_prompt_id) +
                                R"(,"result":{"stopReason":"end_turn"}})");
        (void)mgr->poll_session(kSession, 0, ++now);
    }
};

// A turn whose start the driver's own code fails, twice in a row, then a turn that works (v1 DriverFailureSaid and
// the row's done check).
void driver_failure_case(const TurnCase& tc, const std::string& who_prefix) {
    const std::string kase = "driver-failure/" + tc.id;
    Bench b;
    SETUP(b.open(tc.id), kase + ": bench opens (Grok session on the mock harness)");
    const std::string expected_message = v1_message(tc.message);
    for (int n = 1; n <= 2; ++n) {
        const std::string turn = "turn " + std::to_string(n) + " ";
        b.throw_on_prompt = tc.message;
        StderrCapture cap;
        Status st = Status::ok();
        const std::optional<std::string> escaped = b.submit("synthetic prompt " + std::to_string(n), st);
        const std::string err = cap.take();
        check(!escaped, kase, turn + "the exception does not leave the driver (v1: said, and the driver serves on)",
              escaped ? "escaped DriverSessionManager: " + *escaped : "");
        check(b.snap().open_turn == 0 && b.snap().queue.empty(), kase,
              turn + "ends (v1: error then done for the turn)",
              "open_turn=" + std::to_string(b.snap().open_turn) + " queue=" + std::to_string(b.snap().queue.size()));
        const std::optional<std::string> cause = last_cause_of(b.snap());
        check(cause.has_value(), kase, turn + "keeps the cause its error was said with (who reads it)",
              "SessionSnapshot has no last_cause: v2 drops proto::Error::cause");
        if (cause) {
            std::string why;
            check(said_as_v1(*cause, expected_message, why), kase, turn + "cause is said as v1 says it", why);
        }
        const std::string want_on_stderr = cause ? *cause : std::string("The driver failed the turn: ");
        check(err.find(want_on_stderr) != std::string::npos &&
                  (expected_message.empty() || err.find(expected_message) != std::string::npos),
              kase, turn + "the same sentence is on stderr (the server's log)",
              ROW09_CAPTURE_STDERR ? "stderr had: " + err : "stderr not captured on this platform");
        check(err.find("invalid or late") == std::string::npos, kase,
              turn + "never said as the harness failing to start or answering late");
        check(b.shown_down(), kase, turn + "who: down while idle after a turn that ended in an error (" + who_prefix +
              "...)");
    }
    b.throw_on_prompt.reset();
    b.last_prompt_id.reset();
    Status st = Status::ok();
    const std::optional<std::string> escaped = b.submit("synthetic prompt 3", st);
    check(!escaped && st.is_ok() && b.snap().open_turn != 0, kase, "turn 3 opens (the driver went on)",
          escaped ? "escaped: " + *escaped : st.message());
    b.finish_turn();
    check(b.snap().open_turn == 0 && b.shown_idle(), kase, "turn 3 succeeds and who shows idle again");
}

// The harness's own line that is not JSON: said as the harness's, and the turn ends (v1 Rpc.read).
void not_json_case(const Fixture& fx) {
    const std::string kase = "harness/not-json-line";
    Bench b;
    SETUP(b.open("not-json"), kase + ": bench opens (Grok session on the mock harness)");
    Status st = Status::ok();
    const std::optional<std::string> escaped = b.submit("synthetic prompt 1", st);
    check(!escaped && st.is_ok() && b.snap().open_turn != 0, kase, "turn 1 opens");
    b.host.enqueue_stdout_all(fx.not_json_line);
    (void)b.mgr->poll_session(kSession, 0, ++b.now);
    check(b.snap().open_turn == 0, kase, "a harness line that is not JSON ends the turn in an error",
          "open_turn=" + std::to_string(b.snap().open_turn) + " (v2 skips the line and leaves the turn open)");
    const std::optional<std::string> cause = last_cause_of(b.snap());
    check(cause && *cause == fx.not_json_cause, kase, "cause is \"" + fx.not_json_cause + "\"",
          cause ? "was: " + *cause : "SessionSnapshot has no last_cause");
    if (b.snap().open_turn != 0) b.finish_turn(); // free the session for the next turn either way
    b.last_prompt_id.reset();
    const std::optional<std::string> escaped2 = b.submit("synthetic prompt 2", st);
    check(!escaped2 && st.is_ok() && b.snap().open_turn != 0, kase, "turn 2 opens (the driver went on)");
    b.finish_turn();
    check(b.snap().open_turn == 0 && b.shown_idle(), kase, "turn 2 succeeds");
}

} // namespace

int main() {
    v1p::card("v1_parity_row_09");
    // A driver's own failure is not kept as the turn's cause or said on stderr (row 9).
    v1p::expected_fail({
        {"driver-failure/type-error", "a drivers own failure is not kept as the turns cause or said on stderr"},
        {"driver-failure/key-error", "a drivers own failure is not kept as the turns cause or said on stderr"},
        {"driver-failure/runtime-error", "a drivers own failure is not kept as the turns cause or said on stderr"},
        {"driver-failure/empty-message", "a drivers own failure is not kept as the turns cause or said on stderr"},
        {"driver-failure/whitespace-collapsed", "a drivers own failure is not kept as the turns cause or said on stderr"},
        {"driver-failure/long-message-cut", "a drivers own failure is not kept as the turns cause or said on stderr"},
        {"harness/not-json-line", "a drivers own failure is not kept as the turns cause or said on stderr"},
    });
    Fixture fx;
    SETUP(load_fixture(fx), std::string("cannot read ") + ROW09_FIXTURE_DIR + "/cases.json");
    // Each case's Bench ends with its function, before finish().
    for (const auto& tc : fx.turns) driver_failure_case(tc, fx.who_why_prefix);
    not_json_case(fx);
    return v1p::finish();
}
