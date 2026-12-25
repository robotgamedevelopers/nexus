// The commands nexus answers itself, typed in the prompt of the real window: /info, /agents, /compact and /update
// (app/engine/server_commands.cpp, scripts/views/command_answers.star). v1.0.80 tests/sync/sync_test.cpp
// conversation_commands and every_command_answered_out_of_credits_and_signed_out.
#include "desktop_test_harness.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace fs = std::filesystem;

constexpr char kResult[] = R"({"type":"result","subtype":"success","is_error":false,"result":"done"})";
constexpr char kOut[] = R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","message":"out"}})";
constexpr char kModels[] =
    R"({"type":"control_response","response":{"subtype":"success","request_id":"init-1","response":{"models":[)"
    R"({"value":"opus","resolvedModel":"claude-opus-5-6","displayName":"Opus","supportedEffortLevels":["low","high"]},)"
    R"({"value":"haiku","resolvedModel":"claude-haiku-4-5","displayName":"Haiku"}]}}})";

void edit(const fs::path& file, const std::string& from, const std::string& to) {
    std::ifstream in(file);
    std::string text{std::istreambuf_iterator<char>(in), {}};
    in.close();
    const auto at = text.find(from);
    require(at != std::string::npos, "the text to edit is in the script");
    text.replace(at, from.size(), to);
    const auto before = fs::last_write_time(file);
    write_fixture(file, text);
    fs::last_write_time(file, before + std::chrono::seconds(5));
}

struct Rig {
    Scratch state{"nexus-server-commands"};
    fs::path game = state.path / "game";
    std::vector<std::string> prompts;   // the lines the drivers were given
    PerSessionMockHost host{[this](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find("\"initialize\"") != std::string_view::npos) return {kModels};
        if (line.find("\"interrupt\"") != std::string_view::npos) return {kResult};
        if (line.find("\"role\":\"user\"") != std::string_view::npos) {
            prompts.emplace_back(line);
            return {make_text_delta("working ")};
        }
        return {};
    }};
    bus::ManualClock clock;
    engine::EngineConfig config;
    std::unique_ptr<engine::UnifiedServerEngine> server;
    std::unique_ptr<Desktop> desktop;
    std::uint64_t sid = 0;

    explicit Rig(const char* repo_root) {
        write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
        const auto dir = state.path / "nexus-config";
        write_fixture(dir / "accounts.json",
                      R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude",)"
                      R"("billing":"subscription","email":"ada_b@example.com"}]})");
        store_claude_fixture_tokens(dir);
        fs::create_directories(game);
        fs::copy(fs::path(repo_root) / "scripts", game / "scripts", fs::copy_options::recursive);
        config.state_dir = state.path.string();
        config.game_dir = game.string();
        config.day1_bridge_nova_clis = false;
        config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8e1";
        config.clock_override = &clock;
        config.driver_process_host_override = &host;
        config.local_roster_window = true;
        open();
    }
    void reopen() {
        desktop.reset();
        server->close();
        server.reset();
        open();
    }
    void open() {
        server = std::make_unique<engine::UnifiedServerEngine>(config);
        const auto opened = server->open();
        if (!opened.ok()) std::cerr << opened.what << '\n';
        require(opened.ok(), "open the server");
        desktop = std::make_unique<Desktop>(*server, config);
        sid = desktop->tab("alpha").session_id;
    }
    ~Rig() { desktop.reset(); }

    const drivers::SessionSnapshot& snap() const { return *server->drivers().session(std::to_string(sid)); }
    // What the window shows after the command: its entries from the one after `from`.
    std::vector<std::string> answers(std::string_view command) {
        const auto count = [&] {
            const auto* shown = desktop->transcript(sid);
            return shown == nullptr ? std::size_t{0} : shown->committed_entries().size();
        };
        const auto given = prompts.size();
        const auto queued = snap().queue.size();
        const auto entries = snap().transcript.size();
        desktop->type_and_submit(desktop->tab("alpha"), command);
        desktop->pump();
        require(prompts.size() == given && snap().queue.size() <= queued, "a command never reaches the AI as a prompt");
        std::vector<std::string> out;
        for (std::size_t i = entries; i < snap().transcript.size(); ++i) {
            const auto& e = snap().transcript[i];
            if (e.kind != drivers::SessionSnapshot::TranscriptItem::Kind::Notice) continue;     // a reply the answer cut
            require(e.answer, "an answer is marked as one");
            out.push_back(e.text);
        }
        if (!out.empty()) {
            require(count() != 0 && desktop->transcript(sid)->committed_entries().back().text == out.back(), "the window shows it");
        }
        return out;
    }
    std::string answer(std::string_view command) {
        const auto all = answers(command);
        if (all.size() != 1) std::cerr << command << ": " << all.size() << " answers\n";
        require(all.size() == 1, "one answer");
        return all.front();
    }
    void work(std::string_view prompt) {
        const auto given = prompts.size();
        desktop->type_and_submit(desktop->tab("alpha"), prompt);
        require(desktop->pump_until([&] { return prompts.size() == given + 1 && snap().open_turn != 0; }), "the AI works");
    }
    void say(const std::string& line) {
        host.enqueue_stdout("alpha", line);
        desktop->pump();
    }
};

void expect(const std::string& got, const std::string& want, const char* what) {
    if (got != want) std::cerr << "got:\n" << got << "\nwant:\n" << want << '\n';
    require(got == want, what);
}

std::string info(const std::string& model, const std::string& effort, const std::string& dir, const char* login = "signed in") {
    return "**Session info**\n\n- **AI:** alpha\n- **Harness:** claude\n- **Account:** ada\\_b@example.com (" +
           std::string(login) + ")\n- **Model:** " + model + "\n- **Effort:** " + effort +
           "\n- **Repository:** unreported\n\n**Working directories**\n\n- ` " + dir + " `";
}

void session_info(const char* root) {
    Rig r(root);
    const std::string dir = r.snap().config.project_dir;
    require(!dir.empty(), "the AI works somewhere");
    expect(r.answer("/info"), info("` unreported `", "harness default", dir), "/info before any driver said its models");
    r.work("one");
    // In the middle of a turn, with words after it: answered at once, the turn as it was.
    expect(r.answer("/info please"), info("` opus ` \u2192 ` claude-opus-5-6 `", "harness default", dir),
           "/info names the model that runs with none chosen");
    require(r.snap().open_turn != 0, "the turn goes on");
    r.say(kResult);
    (void)r.answers("/model haiku");
    (void)r.answers("/effort high");
    expect(r.answer("/info"), info("` haiku ` \u2192 ` claude-haiku-4-5 `", "high", dir), "/info has what was chosen");
    // The words are the game's, changed while nexus runs.
    edit(r.game / "scripts/views/command_answers.star", "DIRECTORIES_TITLE = \"Working directories\"", "DIRECTORIES_TITLE = \"Places\"");
    bool changed = false;
    require(r.server->reload_starlark_if_changed(&changed).ok && changed, "the edited script is taken");
    require(r.answer("/info").find("**Places**") != std::string::npos, "said in the edited words");
}

void agents(const char* root) {
    Rig r(root);
    expect(r.answer("/agents"), "No agents at work", "an idle AI");
    r.work("one");
    expect(r.answer("/agents"), "| Model | Agents |\n|:--|:-:|\n| Opus 5.6 | 1 |\n| **Total** | ==**1**== |", "the AI's own turn");
    for (const char* id : {"a", "b"}) {
        r.say(std::string(R"({"type":"assistant","message":{"content":[{"type":"tool_use","id":"tu_)") + id +
              R"(","name":"Agent","input":{"description":"look","run_in_background":true}}]}})");
        // A child's own message names the model it runs.
        r.say(std::string(R"({"type":"assistant","parent_tool_use_id":"tu_)") + id +
              R"(","message":{"model":"claude-haiku-4-5","content":[]}})");
    }
    require(r.snap().child_count == 2, "two child agents run");
    const auto table = r.answer("/agents all");
    require(table.find("| Haiku 4.5 | 2 |") != std::string::npos && table.find("| Opus 5.6 | 1 |") != std::string::npos &&
                table.find("==**3**==") != std::string::npos,
            "a row for each model, and all of them");
    require(table.find("Haiku 4.5") < table.find("Opus 5.6"), "the most agents first");
}

void compact(const char* root) {
    Rig r(root);
    r.work("blue");
    expect(r.answer("/compact"), "Finish or stop the current work before changing its context.", "refused in a turn");
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "green");
    expect(r.answer("/compact"), "Finish or stop the current work before changing its context.", "and with a prompt waiting");
    require(r.snap().open_turn != 0 && r.snap().queue.size() == 1, "the work is intact");
    r.say(kResult);
    r.say(kResult);
    require(r.snap().open_turn == 0 && r.snap().queue.empty(), "all is done");
    expect(r.answer("/compact now"), "Use /compact on its own.", "with words after it");
    const auto entries = r.snap().transcript.size();
    const auto drivers = r.host.spawned_specs().size();
    require(r.answers("/compact").empty(), "taken, it says nothing");
    require(r.snap().transcript.size() == entries, "and the conversation is as it was");
    r.work("Continue");
    require(r.host.spawned_specs().size() == drivers + 1, "a fresh harness");
    const auto& told = r.prompts.back();
    require(told.find("The person: blue") != std::string::npos && told.find("The person compacted this conversation at") != std::string::npos,
            "told the conversation so far");
    require(r.desktop->transcript(r.sid)->committed_entries().back().text == "Continue", "which the person is not shown");
}

void update(const char* root) {
    Rig r(root);
    expect(r.answer("/update"), "Harness updates are unavailable on this server.", "nothing here updates a harness");
    unsigned asked = 0;
    bool fails = false;
    r.server->on_harness_update([&] {
        ++asked;
        return fails ? store::Status::failed("disk full") : store::Status::ok();
    });
    expect(r.answer("/update all"), "Use /update on its own to refresh all harnesses.", "with words after it");
    require(asked == 0, "which asks for nothing");
    const auto two = r.answers("/update");
    require(asked == 1 && two.size() == 2 && two[0] == "Requesting a refresh for all harnesses." &&
                two[1] == "All harnesses are due. The next session on each will check its binary and model list.",
            "asked once, and said");
    fails = true;
    require(r.answers("/update").back() == "Could not schedule the global refresh: disk full", "a failure says why");
}

// A session whose harness had no login is held, over a restart of the server too: /info says so.
void signed_out(const char* root) {
    Rig r(root);
    // A Mock driver says it plainly.
    const auto as = [&](drivers::Harness harness) {
        auto config = r.snap().config;
        config.harness = harness;
        require(r.server->drivers().create_or_update_session(std::move(config)).is_ok(), "switch the harness");
    };
    as(drivers::Harness::Mock);
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "one");
    require(r.desktop->pump_until([&] { return r.snap().open_turn != 0; }), "the AI works");
    drivers::proto::Error refused;
    refused.turn = r.snap().open_turn;
    refused.code = drivers::proto::ErrorCode::NoCredential;
    refused.cause = "no login";
    r.say(drivers::proto::encode_driver_message(refused));
    as(drivers::Harness::Claude);
    require(r.snap().sign_in_held, "the session is held for its sign-in");
    require(r.answer("/info").find("ada\\_b@example.com (signed out)") != std::string::npos, "/info says signed out");
    r.reopen();
    require(r.snap().sign_in_held, "still held");
    require(r.answer("/info").find("(signed out)") != std::string::npos, "and says so after a restart");
}

// Out of credits, each is still answered by nexus.
void out_of_credits(const char* root) {
    Rig r(root);
    r.work("one");
    r.say(kOut);
    r.say(kResult);
    require(r.snap().credits.out(), "the account is out");
    require(r.answer("/info").find("**Session info**") == 0, "/info");
    expect(r.answer("/agents"), "No agents at work", "/agents");
    require(r.answers("/compact").empty() && r.snap().vendor_session_id.empty(), "/compact");
    require(!r.answers("/update").empty(), "/update");
    require(r.snap().credits.out(), "and it is still out");
}

// A command whose answering script fails blames the command, never the driver: /info with a broken
// command_answers.star is answered with words naming /info, and no driver failure is recorded for it.
void script_failure(const char* root) {
    Rig r(root);
    // A runtime failure only: the reload's own tests call session_info with another AI, so the tree loads.
    edit(r.game / "scripts/views/command_answers.star", "def session_info(state):",
         "def session_info(state):\n    if state[\"ai\"] == \"alpha\": fail(\"broken for the test\")");
    bool changed = false;
    require(r.server->reload_starlark_if_changed(&changed).ok && changed, "the broken script is taken");
    const auto out = r.answers("/info");
    require(out.size() == 1, "a failed command is still answered");
    if (out[0].find("/info") == std::string::npos) require(false, "the words name /info");
    if (out[0].find("driver") != std::string::npos || out[0].find("Driver") != std::string::npos)
        require(false, "the words never blame the driver");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        session_info(argv[1]);
        agents(argv[1]);
        compact(argv[1]);
        update(argv[1]);
        signed_out(argv[1]);
        out_of_credits(argv[1]);
        script_failure(argv[1]);
        std::cout << "desktop server commands: 7/7 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
