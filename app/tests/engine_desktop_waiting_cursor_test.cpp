// An AI that waits on work it set going itself is shown at work, never stopped: from its own tool call, through the real
// engine and the window's sync, to the look the window draws. v1.0.80: Drivers::waitingInSession (src/server/drivers.cpp)
// and tests/server/notes_test.cpp waitingCursorSurvivesOwnDeclareReleaseRestartAndClose. One made-up driver, a clock set
// by hand, no network.
#include "desktop_test_harness.h"
#include "app/engine/seat_endpoints.h"
#include "app/sync/session_action.h"

#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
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

    // The person's prompt to ada, its turn answered and over.
    void turn(const std::string& words) {
        const auto before = answered_;
        desktop_->type_and_submit(desktop_->tab("ada"), words);
        require(desktop_->pump_until([&] { return answered_ == before + 1 && snap().open_turn == 0; }), "ada's turn ran");
    }
    void command(const std::string& words) {
        desktop_->type_and_submit(desktop_->tab("ada"), words);
        desktop_->pump();
    }

    // A nexus tool, as ada's harness calls it.
    std::string call(const std::string& tool, const std::string& arguments) {
        const std::string said = server_->seat_endpoints()->send_virtual_request(
            std::to_string(ada_), false,
            R"({"jsonrpc":"2.0","id":)" + std::to_string(++request_) + R"(,"method":"tools/call","params":{"name":")" + tool +
                R"(","arguments":)" + arguments + "}}");
        std::cout << tool << ": " << said << '\n';   // read when a check fails
        desktop_->pump();
        return said;
    }

    void close_last() {
        const auto was = ada_;
        require(desktop_->window().send_session_action(sync::kCmdSessionClose, was).is_ok(),
                "close ada's last conversation");
        require(desktop_->pump_until([&] { return desktop_->tab("ada").session_id != was; }),
                "a fresh conversation stands in its place");
        ada_ = desktop_->tab("ada").session_id;
    }

    bool cursor_stopped() const { return server_->cursor_engine().stopped("ada"); }

    void shows(sync::CursorLook want, const char* when) {
        desktop_->pump();
        const auto got = desktop_->shell().cursor_for_session(ada_).state().look;
        if (got != want) {
            throw std::runtime_error(std::string(when) + ": drawn " + sync::cursor_look_name(got) + ", not " +
                                     sync::cursor_look_name(want));
        }
    }

private:
    const drivers::SessionSnapshot& snap() const { return *server_->drivers().session(std::to_string(ada_)); }

    Scratch state_{"nexus-waiting"};
    bus::ManualClock clock_;
    unsigned answered_ = 0;
    int request_ = 100;
    PerSessionMockHost host_{[this](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "ada" || line.find("\"type\":\"user\"") == std::string_view::npos) return {};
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

    // The stop drops the wake and releases what was declared: grey, and still grey once the person has prompted.
    room.turn("go on");
    require(has(room.call("nexus_own", R"({"action":"declare","what":"another bench"})"), "Declared own-2"), "own-2");
    room.command("/stop");
    room.shows(Look::Grey, "stopped by the person");
    room.turn("again");
    room.shows(Look::Grey, "what was waited on before the stop is gone");
    require(!has(room.call("nexus_own", R"({"action":"list"})"), "own-2"), "the stop released the declaration");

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

    // Closing the AI's last conversation is its blank slate too: what was declared is released, the cursor knows the AI is
    // stopped, and the fresh conversation shows grey.
    room.close_last();
    room.shows(Look::Grey, "the last conversation was closed");
    require(room.cursor_stopped(), "closing the last conversation stops the cursor too");
    require(!has(room.call("nexus_own", R"({"action":"list"})"), "own-4"), "closing the last conversation released own-4");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        run(argv[1]);
        std::cout << "desktop waiting cursor passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
