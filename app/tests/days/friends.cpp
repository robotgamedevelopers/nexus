// v1.0.80 src/sync/hub.cpp (apply, busStatus, applyMessage), friend_notes.cpp
// (changes, observe, ready), tests/store/durable_test.cpp (friend_status, friend_notes).
// Drive the two ends separately. Only the mock driver sees a riding note.
#include "app/tests/desktop_test_harness.h"
#include "app/broker/json.h"
#include "day_window.h"

#include <iostream>

namespace {
using namespace nexus::app;
using namespace nexus::app::test;
using Text = std::string;
using Lines = std::vector<Text>;

constexpr char heading[] = "nexus friend status (from nexus itself; no reply is needed):";
constexpr char working[] = "beta started working.";
constexpr char answer[] = R"({"type":"result","subtype":"success","is_error":false,"result":"done"})";

bool has(const Text& text, const Text& part) { return text.find(part) != Text::npos; }

struct Day {
    Scratch dir{"nexus-day-friends"};
    bus::ManualClock clock;
    Lines prompts;
    PerSessionMockHost host{[this](const Text&, std::string_view line) -> Lines {
        if (line.find("\"interrupt\"") != line.npos) return {answer};
        if (line.find("\"role\":\"user\"") == line.npos && line.find("\"type\":\"user\"") == line.npos)
            return {};
        prompts.emplace_back(line);
        if (line.find("HOLD_") != line.npos) return {make_text_delta("working ")};
        if (line.find("BACK_BETA") != line.npos) {
            return {make_text_delta("Shall I continue?"),
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                    R"({"type":"result","subtype":"success","is_error":false,"result":"Shall I continue?"})"};
        }
        return {make_text_delta("done"), answer};
    }};
    engine::EngineConfig config;
    std::unique_ptr<engine::UnifiedServerEngine> server;
    std::unique_ptr<Desktop> win;
    unsigned sequence = 0;

    explicit Day(const char* root) {
        write_roster_fixtures(dir.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},)"
                                        R"({"name":"beta","accounts":["fixture"],"admin":true}]})");
        config.state_dir = dir.path.string();
        config.game_dir = root;
        config.login_home = (dir.path / "login-home").string();
        std::filesystem::create_directories(config.login_home);
        config.login_reach_override = [](const Text&) { return Text{}; };
        config.day1_bridge_nova_clis = false;
        config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d3";
        config.clock_override = &clock;
        config.driver_process_host_override = &host;
        config.local_roster_window = true;
        open();
    }
    void open() {
        server = std::make_unique<engine::UnifiedServerEngine>(config);
        require(server->open().ok(), "open server");
        reopen();
        tick(2000);  // Observe both seats before anything changes.
    }
    void reopen() {
        win.reset();
        win = std::make_unique<Desktop>(*server, config);
    }
    void tick(unsigned ms = 31000) {
        clock.advance(ms);
        win->pump();
    }
    std::uint64_t id(const Text& ai) const { return win->tab(ai).session_id; }
    bool busy(const Text& ai) const {
        const auto* snap = server->drivers().session(std::to_string(id(ai)));
        return snap && snap->open_turn != 0;
    }
    void send(const Text& ai, const Text& token, bool hold = false) {
        const auto before = prompts.size();
        win->type_and_submit(win->tab(ai), token);
        require(win->pump_until([&] { return prompts.size() > before && busy(ai) == hold; }),
                "turn reached the expected state");
        require(prompts.size() == before + 1 && has(prompts.back(), token), "one matching prompt");
        tick(1500);  // v1 friend readings are spaced by at least one second.
    }
    void start() {
        send("beta", "HOLD_BETA", true);
        tick();
        require(prompts.size() == 1 && !busy("alpha"), "an ordinary change must not wake alpha");
    }
    Text status(const Text& args, const Text& tool = "nexus_bus_status") {
        broker::CallerContext caller{"alpha", "pat", "robotgamedevelopers", true,
                                     std::to_string(id("alpha")), false, {}, {}, "fixture"};
        const Text rpc = R"({"jsonrpc":"2.0","method":"tools/call","id":)" + std::to_string(++sequence) +
                         R"(,"params":{"name":")" + tool + R"(","arguments":)" + args + "}}";
        broker::JsonValue doc;
        Text why, text;
        require(broker::parse_json(server->broker().handle_json(caller, rpc), doc, why), "parse status");
        const auto* result = doc.find("result");
        const auto* content = result ? result->find("content") : nullptr;
        bool error = false;
        if (result) (void)result->get_bool("isError", error);
        require(!error && content && content->is_array() && !content->array_val.empty() &&
                content->array_val[0].get_string("text", text), "status tool answered");
        std::cerr << text << '\n';
        return text;
    }
    Text who() { return status(R"({"action":"who","name":"beta"})"); }
    void receive() {
        send("alpha", "FIRST_READ");
        const auto& line = prompts.back();
        require(line.find("FIRST_READ") < line.find(heading) && line.find(heading) < line.find(working) &&
                has(line, working) && line.find(working) == line.rfind(working) && !has(line, "alpha started working."), "one friend's notice after the words");
        const auto visible = day_view(*win, id("alpha"));
        require(has(visible, "FIRST_READ") && !has(visible, heading) && !has(visible, working),
                "person sees their words alone");
        send("alpha", "NEXT_READ");
        require(!has(prompts.back(), working), "already given");
    }
};

#include "job_and_outage.inc"

void run(Day& d, const Text& scene) {
    if (scene == "job_and_outage") {
        job_and_outage(d);
    } else if (scene == "ordinary") {
        d.start();
        d.receive();
        require(has(d.status(R"({"action":"who","name":"live"})"), "beta\tworking\tpips 1"),
                "working friend in the live roster");
    } else if (scene == "restart") {
        // Hub::notifyOff keeps a counter per kind and AI across server restarts.
        require(has(d.status(R"({"action":"notify","off":"working"})"), "Off: working."), "mute working");
        d.win.reset();
        d.server->close();
        d.server.reset();
        d.open();
        require(has(d.status(R"({"action":"notify"})"), "Off: working."), "mute survived server restart");
        d.start();
        d.send("alpha", "MUTED");
        require(!has(d.prompts.back(), working), "working filtered");
        enqueue_completion(d.host, "beta", "done", "done");
        require(d.win->pump_until([&] { return !d.busy("beta"); }), "beta finished");
        d.tick(1500);
        d.tick();
        d.send("alpha", "UNMUTED_KIND");
        require(has(d.prompts.back(), "beta finished its turn and is at rest."), "turn-ended still enabled");
    } else if (scene == "tabs") {
        const auto first = d.id("beta");
        d.send("beta", "HOLD_FIRST", true);
        require(d.win->window().create_session_for_ai("beta").is_ok(), "create second tab");
        require(d.win->window().flush_composer_checkpoint_for_test().ok(), "flush create");
        const auto tab = d.win->tab("beta").tab_id;
        require(d.win->pump_until([&] {
            const auto* sessions = d.win->shell().tab_sessions(tab);
            return sessions && sessions->size() == 2;
        }), "two tabs");
        const auto second = d.win->shell().tab_sessions(tab)->front();
        require(first != second && d.win->shell().select_session(tab, second, 0).is_ok(), "show second tab");
        d.win->pump();
        d.send("beta", "HOLD_SECOND", true);
        const auto* original = d.server->drivers().session(std::to_string(first));
        require(original && original->open_turn != 0, "first still working");
        const Text who = d.who();
        const auto a = who.find("beta\tsession\tnexus-beta-" + std::to_string(first) + "\t");
        const auto b = who.find("beta\tsession\tnexus-beta-" + std::to_string(second) + "\t");
        require(a < b && b != Text::npos && has(who, "beta\tworking\tpips 2"), "two pips, oldest session first");
        const Text old_tab = who.substr(a, who.find('\n', a) - a);
        const Text new_tab = who.substr(b, who.find('\n', b) - b);
        require(has(old_tab, "\tpip blue") && has(new_tab, "\tpip blue"), "both tabs working");
    } else if (scene == "stop") {
        d.start();
        d.win->type_and_submit(d.win->tab("beta"), "/stop");
        require(d.win->pump_until([&] { return d.server->bus().stopped("beta") && !d.busy("beta"); }), "stopped");
        d.tick(1500);
        d.tick();
        require(has(d.who(), "beta\tstopped\tnexus holds messages and wakes for it until the person prompts it"),
                "who explains the stop");
        d.send("alpha", "AFTER_STOP");
        require(has(d.prompts.back(), "beta is stopped: nexus holds what you send it until the person prompts it") &&
                !has(d.prompts.back(), "beta finished its turn"), "stop is not a normal completion");
        d.send("beta", "HOLD_RESUME", true);
        d.tick();
        d.send("alpha", "AFTER_RESUME");
        require(has(d.prompts.back(), "beta was prompted again: its stop is over."), "friend sees stop lifted");
    } else {
        require(scene == "reopen", "unknown scene");
        d.send("alpha", "HOLD_ALPHA", true);
        d.send("beta", "HOLD_BETA", true);
        d.tick();
        d.reopen();
        require(d.busy("alpha") && d.busy("beta") && d.prompts.size() == 2, "no mid-turn notice on reconnect");
        enqueue_completion(d.host, "alpha", "done", "done");
        require(d.win->pump_until([&] { return !d.busy("alpha"); }), "alpha finished");
        d.receive();
        d.reopen();
        require(!has(day_view(*d.win, d.id("alpha")), heading), "no notice in reopened transcript");
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 3, "repo and scene");
        Day d(argv[1]);
        run(d, argv[2]);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "friend day: " << e.what() << '\n';
        return 1;
    }
}
