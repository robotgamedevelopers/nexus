// An AI that waits on work it set going itself is shown at work, never stopped: from its own tool call, through the real
// engine and the window's sync, to the look the window draws. v1.0.80: Drivers::waitingInSession (src/server/drivers.cpp)
// and tests/server/notes_test.cpp waitingCursorSurvivesOwnDeclareReleaseRestartAndClose. One made-up driver, a clock set
// by hand, no network.
#include "desktop_test_harness.h"
#include "app/broker/ssh_github.h"
#include "app/engine/seat_endpoints.h"
#include "app/sync/session_action.h"

#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

class Room {
public:
    explicit Room(const char* repo_root) {
        write_roster_fixtures(
            state_.path,
            R"({"version":2,"ais":[{"name":"ada","accounts":["fixture"],"admin":true},{"name":"bo","accounts":["fixture"],"admin":true}]})");
        config_.state_dir = state_.path.string();
        config_.game_dir = repo_root;
        config_.day1_bridge_nova_clis = false;
        config_.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8e1";
        config_.clock_override = &clock_;
        config_.driver_process_host_override = &host_;
        config_.local_roster_window = true;
        open();
    }
    ~Room() { close(); }

    void open() {
        server_ = std::make_unique<engine::UnifiedServerEngine>(config_);
        const auto opened = server_->open();
        if (!opened.ok()) throw std::runtime_error("open the server: " + opened.what);
        desktop_ = std::make_unique<Desktop>(*server_, config_);
        ada_ = desktop_->tab("ada").session_id;
    }
    void close() {
        desktop_.reset();
        if (server_) server_->close();
        server_.reset();
    }

    std::uint64_t session() const { return ada_; }

    std::uint64_t another() {
        constexpr std::uint64_t kNewPages = std::uint64_t{1} << 52;
        desktop_->select(desktop_->tab("ada"));
        require(desktop_->window().new_session("second").is_ok(), "open another conversation for ada");
        require(desktop_->pump_until([&] {
            const auto s = desktop_->tab("ada").session_id;
            if (s == 0 || s == ada_ || s >= kNewPages) return false;
            const auto* ds = server_->drivers().session(std::to_string(s));
            return ds != nullptr && ds->open_turn == 0 && server_->cursor_engine().is_open(s);
        }), "ada's second conversation is ready");
        return desktop_->tab("ada").session_id;
    }

    void close_session(std::uint64_t sid) {
        require(desktop_->window().send_session_action(sync::kCmdSessionClose, sid).is_ok(), "close conversation");
        require(desktop_->pump_until([&] { return !server_->cursor_engine().is_open(sid); }),
                "the closed conversation left the cursor");
    }

    // The person's prompt to ada, its turn answered and over.
    void turn(const std::string& words) {
        const auto before = answered_;
        desktop_->type_and_submit(desktop_->tab("ada"), words);
        require(desktop_->pump_until([&] {
            const auto sid = desktop_->tab("ada").session_id;
            const auto* ds = server_->drivers().session(std::to_string(sid));
            return answered_ == before + 1 && ds != nullptr && ds->open_turn == 0;
        }), "ada's turn ran");
    }
    // One that goes on until end_turn: a tool is called in it.
    void open_turn(const std::string& words) {
        holds_ = true;
        desktop_->type_and_submit(desktop_->tab("ada"), words);
        require(desktop_->pump_until([&] {
            const auto* ds = server_->drivers().session(std::to_string(ada_));
            return ds != nullptr && ds->open_turn != 0;
        }), "ada's turn is open");
        holds_ = false;
    }
    void end_turn() {
        host_.enqueue_stdout("ada", R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"interrupted"})");
        require(desktop_->pump_until([&] {
            const auto* ds = server_->drivers().session(std::to_string(ada_));
            return ds != nullptr && ds->open_turn == 0 && !ds->driver_alive;
        }), "the stopped turn is over, and its driver");
    }
    void command(const std::string& words) {
        desktop_->type_and_submit(desktop_->tab("ada"), words);
        desktop_->pump();
    }

    // A nexus tool, as ada's harness calls it in `sid`.
    std::string call_in(std::uint64_t sid, const std::string& tool, const std::string& arguments) {
        const std::string said = server_->seat_endpoints()->send_virtual_request(
            std::to_string(sid), false,
            R"({"jsonrpc":"2.0","id":)" + std::to_string(++request_) + R"(,"method":"tools/call","params":{"name":")" + tool +
                R"(","arguments":)" + arguments + "}}");
        std::cout << tool << ": " << said << '\n';   // read when a check fails
        desktop_->pump();
        return said;
    }
    std::string call(const std::string& tool, const std::string& arguments) { return call_in(ada_, tool, arguments); }

    // An automatic nexus_ssh declaration when a run outlives its call in `sid`.
    void finish_running_ssh_in(std::uint64_t sid, const std::string& job) {
        broker::CallerContext caller;
        caller.ai_name = "ada";
        caller.session_id = std::to_string(sid);
        broker::BrokerRunPlan plan;
        plan.action = "run";
        plan.target = "bench1";
        plan.ssh_job = job;
        plan.ssh_command = "ninja -C build";
        plan.timeout_seconds = 60;
        broker::CommandOutput out;
        out.exit_code = 0;
        out.stdout_text = "nexus-job-started " + job + "\nnexus-job-running " + job + " 0\n";
        (void)broker::finish_ssh(caller, plan, out, server_->broker().ledger());
        desktop_->pump();
    }

    std::size_t held_declarations() const { return server_->owned_ledger().list("ada").size(); }

    void close_last() {
        const auto was = ada_;
        require(desktop_->window().send_session_action(sync::kCmdSessionClose, was).is_ok(),
                "close ada's last conversation");
        require(desktop_->pump_until([&] { return desktop_->tab("ada").session_id != was; }),
                "a fresh conversation stands in its place");
        ada_ = desktop_->tab("ada").session_id;
    }

    // As when the cursor's own write of the stop failed, and then its write of the stop's end.
    void missed_by_the_cursor() {
        require(server_->bus().stop_by_person("ada").ok && !cursor_stopped(), "stopped, and the cursor not told");
        desktop_->pump();
        require(cursor_stopped(), "the cursor has a stop it missed");
        require(server_->bus().prompted_by_person("ada").ok && cursor_stopped(), "the stop ended, and the cursor not told");
        desktop_->pump();
        require(!cursor_stopped(), "the cursor has the end of a stop it missed");
    }

    bool cursor_stopped() const { return server_->cursor_engine().stopped("ada"); }

    void shows_in(std::uint64_t sid, sync::CursorLook want, const char* when) {
        desktop_->pump();
        const auto got = desktop_->shell().cursor_for_session(sid).state().look;
        if (got != want) {
            throw std::runtime_error(std::string(when) + ": drawn " + sync::cursor_look_name(got) + ", not " +
                                     sync::cursor_look_name(want));
        }
    }
    void shows(sync::CursorLook want, const char* when) { shows_in(ada_, want, when); }

private:
    Scratch state_{"nexus-waiting"};
    bus::ManualClock clock_;
    unsigned answered_ = 0;
    bool holds_ = false;
    int request_ = 100;
    PerSessionMockHost host_{[this](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "ada" || line.find("\"type\":\"user\"") == std::string_view::npos) return {};
        if (holds_) return {make_text_delta("Working.")};
        ++answered_;
        return {make_text_delta("Done."), R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                R"({"type":"result","subtype":"success","is_error":false,"result":"Done."})"};
    }};
    engine::EngineConfig config_;
    std::unique_ptr<engine::UnifiedServerEngine> server_;
    std::unique_ptr<Desktop> desktop_;
    std::uint64_t ada_ = 0;
};

bool has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

void run(const char* repo_root) {
    using Look = sync::CursorLook;
    Room room(repo_root);
    room.turn("hello");
    room.shows(Look::Grey, "nothing is waited on");

    // A declaration, until it is released.
    require(has(room.call("nexus_own", R"({"action":"declare","what":"a bench on another machine"})"), "Declared own-1"), "own-1");
    room.shows(Look::Pulse, "a declaration is held");
    require(has(room.call("nexus_own", R"({"action":"release","id":"own-1"})"), "Released own-1"), "own-1 released");
    room.shows(Look::Grey, "the declaration is released");

    // A wake for another AI, and a timer that repeats, are nothing ada waits on (docs/notes.md).
    require(has(room.call("nexus_bus_send", R"({"to":"bo","subject":"later","body":"look","in":"30m"})"), "Scheduled"), "a wake for bo");
    require(has(room.call("nexus_bus_send", R"({"to":"ada","subject":"daily","body":"look","every":"1d","key":"daily"})"), "Scheduled"), "a timer");
    room.shows(Look::Grey, "a wake for another AI and a repeating timer");

    // A wake for itself, over a restart of the server too, before anything has asked for it.
    const std::string wake = room.call("nexus_bus_send", R"({"to":"ada","subject":"check","body":"the bench","in":"30m"})");
    require(has(wake, "Scheduled nw-") || has(wake, "Scheduled "), "a wake for itself");
    room.shows(Look::Pulse, "a wake of its own is to come");
    room.close();
    room.open();
    room.shows(Look::Pulse, "the server started again");

    // The stop drops the wake and releases what was declared: grey, and still grey once the person has prompted, even if a
    // late declare or automatic nexus_ssh declaration arrives while the AI is stopped.
    room.turn("go on");
    require(has(room.call("nexus_own", R"({"action":"declare","what":"another bench"})"), "Declared own-2"), "own-2");
    room.open_turn("work");
    room.command("/stop");
    const std::string late = room.call("nexus_own", R"({"action":"declare","what":"a late bench"})");
    require(has(room.call("nexus_own", R"({"action":"list"})"), "[nexus: your ledger]"), "list stays while stopped");
    require(!has(room.call("nexus_own", R"({"action":"release","id":"own-2"})"), "not while it is being stopped"),
            "release stays while stopped");
    room.end_turn();
    room.shows(Look::Grey, "stopped by the person");
    room.turn("again");
    room.shows(Look::Grey, "what was waited on before or during the stop is gone");
    room.close();
    room.open();
    room.shows(Look::Grey, "still grey after a reopen");
    require(!has(late, "Declared "), "a late declare while stopped is refused");
    require(!has(room.call("nexus_own", R"({"action":"list"})"), "own-2"), "the stop released the declaration");

    room.command("/stop");
    room.finish_running_ssh_in(room.session(), "00000000000000a9");
    require(room.held_declarations() == 0, "an automatic ssh declaration while stopped is refused");
    room.turn("after stopped ssh");
    room.shows(Look::Grey, "still grey after stopped ssh and a new turn");

    // A cleared conversation is not held by what was declared before it; the declaration stays on the ledger.
    require(has(room.call("nexus_own", R"({"action":"declare","what":"a third bench"})"), "Declared own-3"), "own-3");
    room.shows(Look::Pulse, "declared again");
    room.command("/clear");
    room.shows(Look::Grey, "cleared");
    room.turn("a new start");
    room.shows(Look::Grey, "a turn of the new conversation is over");
    require(has(room.call("nexus_own", R"({"action":"list"})"), "own-3"), "own-3 is still listed");
    room.close();
    room.open();
    room.shows(Look::Grey, "cleared, and the server started again");
    room.turn("once more");
    require(has(room.call("nexus_own", R"({"action":"declare","what":"a fourth bench"})"), "Declared own-4"), "own-4");
    room.shows(Look::Pulse, "declared in the new conversation");

    room.missed_by_the_cursor();

    // Closing the AI's last conversation is its blank slate too: what was declared is released, the cursor knows the AI is
    // stopped, and the fresh conversation shows grey.
    room.close_last();
    room.shows(Look::Grey, "the last conversation was closed");
    require(room.cursor_stopped(), "closing the last conversation stops the cursor too");
    require(!has(room.call("nexus_own", R"({"action":"list"})"), "own-4"), "closing the last conversation released own-4");
}

void run_two_tabs(const char* repo_root) {
    using Look = sync::CursorLook;
    Room room(repo_root);
    room.turn("hello");
    const std::uint64_t first = room.session();
    const std::uint64_t second = room.another();
    room.shows_in(first, Look::Grey, "first tab idle");
    room.shows_in(second, Look::Grey, "second tab idle");

    // An automatic nexus_ssh declaration from tab two colours tab two, not tab one.
    room.finish_running_ssh_in(second, "00000000000000b2");
    room.shows_in(second, Look::Pulse, "tab two waits on its ssh job");
    room.shows_in(first, Look::Grey, "tab two's ssh job leaves tab one grey");
    require(has(room.call_in(second, "nexus_own", R"({"action":"release","id":"own-1"})"), "Released own-1"),
            "release tab two's ssh job");
    room.shows_in(second, Look::Grey, "tab two's ssh job released");

    // Tab one sets a one-shot wake addressed to its own tab two: tab two pulses blue, tab one stays grey, and closing tab
    // two moves the wake to tab one.
    const std::string wake_two = room.call_in(
        first, "nexus_bus_send",
        R"({"to":"ada.)" + std::to_string(second) + R"(","subject":"for two","body":"check","in":"30m"})");
    require(has(wake_two, "Scheduled "), "tab one schedules a wake for tab two");
    room.shows_in(second, Look::Pulse, "tab two waits on the wake addressed to it");
    room.shows_in(first, Look::Grey, "tab one stays grey for a wake addressed to tab two");
    room.close_session(second);
    room.shows_in(first, Look::Pulse, "closing tab two moves its wake to tab one");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    int status = 0;
    for (const auto& [name, fn] : std::vector<std::pair<const char*, void (*)(const char*)>>{
             {"single_tab", run}, {"two_tabs", run_two_tabs}}) {
        try {
            fn(argv[1]);
        } catch (const std::exception& error) {
            std::cerr << name << ": " << error.what() << '\n';
            status = 1;
        }
    }
    if (status == 0) std::cout << "desktop waiting cursor passed\n";
    return status;
}
