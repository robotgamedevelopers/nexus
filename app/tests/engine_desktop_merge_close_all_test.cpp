// /merge and /close all, typed (rows D3, v1.0.80 docs/merge.md; fixtures tests/fixtures/v1-parity/merge-close/):
// every session of the AI is stopped first and archived at once, never waited on, and one session is left.
// A restart finishes what a merge left behind: its sources come back and what its stops dropped is queued again,
// once. Archiving the merged session revives nothing. Through the real window and server, with mock drivers.
#include "desktop_test_harness.h"
#include "app/engine/merge_record.h"
#include "app/sync/picker_info.h"
#include "app/sync/session_action.h"
#include "app/sync/session_info.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace fs = std::filesystem;

constexpr char kResult[] = R"({"type":"result","subtype":"success","is_error":false,"result":"done"})";

struct Rig {
    Scratch state{"nexus-merge-close-all"};
    fs::path game = state.path / "game";
    bool answer = false;                // whether each prompt's turn ends at once
    std::vector<std::string> prompts;   // the lines the drivers were given
    std::size_t interrupts = 0;         // stop lines written to a driver
    // By value, ahead of the server: drivers are reaped before their host goes.
    PerSessionMockHost host{[this](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find("\"interrupt\"") != std::string_view::npos) {
            ++interrupts;
            return {kResult};
        }
        if (line.find("\"role\":\"user\"") == std::string_view::npos) return {};
        prompts.emplace_back(line);
        if (answer) return {make_text_delta("ok"), kResult};
        return {make_text_delta("working ")};
    }};
    bus::ManualClock clock;
    engine::EngineConfig config;
    std::unique_ptr<engine::UnifiedServerEngine> server;
    std::unique_ptr<Desktop> desktop;

    explicit Rig(const char* repo_root) {
        write_roster_fixtures(state.path, R"({"version":2,"ais":[)"
                                          R"({"name":"alpha","accounts":["fixture"],"admin":true}]})");
        const auto dir = state.path / "nexus-config";
        fs::create_directories(dir);
        write_fixture(dir / "accounts.json",
                      R"({"version":3,"owner":"pat","accounts":[)"
                      R"({"name":"fixture","provider":"claude","billing":"subscription"}]})");
        store_claude_fixture_tokens(dir);
        (void)game;
        config.state_dir = state.path.string();
        config.game_dir = repo_root;
        config.day1_bridge_nova_clis = false;
        config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d4";
        config.clock_override = &clock;
        config.driver_process_host_override = &host;
        config.local_roster_window = true;
            open();
        }
    void open() {
        server = std::make_unique<engine::UnifiedServerEngine>(config);
        const auto opened = server->open();
        if (!opened.ok()) std::cerr << opened.what << '\n';
        require(opened.ok(), "open the server");
        desktop = std::make_unique<Desktop>(*server, config);
        desktop->select(desktop->tab("alpha"));
    }
    void reopen() {
        desktop.reset();
        server->close();
        server.reset();
        open();
    }
    const drivers::SessionSnapshot& snap(std::uint64_t sid) const {
        const auto* s = server->drivers().session(std::to_string(sid));
        require(s != nullptr, "the server holds the session");
        return *s;
    }
    std::string last_entry(std::uint64_t sid) const {
        const auto& transcript = snap(sid).transcript;
        return transcript.empty() ? "" : transcript.back().text;
    }
    std::uint64_t shown() const { return desktop->tab("alpha").session_id; }
    std::vector<std::uint64_t> open_sessions() const {
        const auto* ids = desktop->shell().tab_sessions(desktop->tab("alpha").tab_id);
        return ids ? *ids : std::vector<std::uint64_t>{};
    }
    bool is_open(std::uint64_t sid) const {
        const auto ids = open_sessions();
        return std::find(ids.begin(), ids.end(), sid) != ids.end();
    }
    void type(const std::string& text) { desktop->type_and_submit(desktop->tab("alpha"), text); }
    void act(const char* command, std::uint64_t sid, const std::string& text = {}) {
        require(desktop->window().send_session_action(command, sid, text).is_ok(), "send the act");
        require(desktop->window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
        require(desktop->pump_until([&] { return desktop->window_sync()->pending_command_count() == 0; }), "it is answered");
        desktop->pump();
    }
    std::uint64_t another() {
        const auto before = open_sessions();
        require(desktop->window().create_session_for_ai("alpha").is_ok(), "ask for a session");
        require(desktop->window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
        require(desktop->pump_until([&] { return open_sessions().size() == before.size() + 1; }), "a session is made");
        const auto made = open_sessions().front();
        require(desktop->shell().select_session(desktop->tab("alpha").tab_id, made, 0).is_ok(), "show it");
        desktop->pump();
        return made;
    }
    auto listed() const { return sync::read_replicated_archived_sessions(*desktop->window_sync(), "alpha"); }
};

// Misuse is said, and nothing merges: the window's words, the server's usage.
void misuse_says_how(const char* root) {
    Rig r(root);
    const auto only = r.shown();
    const auto entries = r.snap(only).transcript.size();
    r.type("/merge extra");
    require(r.desktop->pump_until([&] { return r.snap(only).transcript.size() == entries + 1; }), "misuse is answered");
    require(r.last_entry(only) == "Use /merge on its own: it merges every session of this AI into one.",
            "the /merge usage is said");
    r.type("/close all extra");
    require(r.desktop->pump_until([&] { return r.snap(only).transcript.size() == entries + 2; }), "answered again");
    require(r.last_entry(only) ==
                "/close takes nothing after it but all: /close all closes every session of this AI.",
            "the /close all usage is said");
    require(r.open_sessions().size() == 1 && r.prompts.empty(), "misuse merges and sends nothing");
}

// /merge (fixture 01): a busy session is stopped first, then archived with the rest; never waited on, never refused
// for busyness; its queue is dropped; one merged session named "merged" is left, opening with the v1 words.
void merge_stops_busy(const char* root) {
    Rig r(root);
    const auto first = r.shown();
    const auto second = r.another();
    r.type("one");
    require(r.desktop->pump_until([&] { return r.snap(second).open_turn != 0; }), "the AI works");
    r.type("two");
    require(r.snap(second).queue.size() == 1, "one waits");
    const auto prompts_before = r.prompts.size();
    const auto interrupts_before = r.interrupts;
    r.type("/merge");
    require(r.desktop->pump_until([&] { return r.open_sessions().size() == 1; }),
            "every session is archived at once");
    const auto merged = r.shown();
    require(merged != first && merged != second, "one new session is left");
    require(!r.is_open(first) && !r.is_open(second), "the sources stay archived");
    require(r.interrupts > interrupts_before, "the busy session was stopped first");
    require(!r.snap(second).driver_alive && r.snap(second).open_turn == 0 && r.snap(second).queue.empty(),
            "its driver is ended and what waited is dropped");
    require(r.prompts.size() == prompts_before + 1, "only the merged session's opening is sent");
    for (const auto& line : r.prompts) require(line.find("two") == std::string::npos, "what waited was never sent");
    require(!r.server->bus().stopped("alpha"), "the merge stops no AI");
    require(sync::read_replicated_session_name(*r.desktop->window_sync(), merged) == "merged",
            "the new session is named merged");
    const auto opening = "You have now merged into one session, from alpha." + std::to_string(first) + ", alpha." +
                         std::to_string(second) + ".";
    require(r.prompts.back().find(opening) != std::string::npos, "its AI gets the v1 opening");
    require(r.last_entry(merged) == "Merged 2 sessions of alpha into one.", "the merge is said");
    require(r.desktop->pump_until([&] { return r.listed().size() == 2; }), "both sources are listed archived");
}

// /close all (fixture 02): the blank slate's per-session stop, as /merge's, its queue dropped; one fresh session with
// the AI's own model and effort, an empty context and a "Closed all" notice; the AI itself goes on.
void close_all_drops_the_queue(const char* root) {
    Rig r(root);
    const auto first = r.shown();
    const auto second = r.another();
    r.act(sync::kCmdSessionSetModel, second, "opus");
    r.type("one");
    require(r.desktop->pump_until([&] { return r.snap(second).open_turn != 0; }), "the AI works");
    r.type("two");
    require(r.snap(second).queue.size() == 1, "one waits");
    const auto prompts_before = r.prompts.size();
    const auto interrupts_before = r.interrupts;
    r.type("/close all");
    require(r.desktop->pump_until([&] { return r.open_sessions().size() == 1; }), "every session is archived at once");
    const auto fresh = r.shown();
    require(fresh != first && fresh != second, "one fresh session is left");
    require(r.interrupts > interrupts_before, "the busy session was stopped first");
    require(!r.snap(second).driver_alive && r.snap(second).open_turn == 0 && r.snap(second).queue.empty(),
            "its driver is ended and what waited is dropped");
    require(r.prompts.size() == prompts_before, "what waited was never sent");
    require(!r.server->bus().stopped("alpha"), "no AI is stopped");
    require(r.snap(fresh).transcript.size() == 1 &&
                r.last_entry(fresh) == "Closed all sessions of alpha. This is a fresh session.",
            "an empty context with the Closed all notice");
    require(sync::read_replicated_session_name(*r.desktop->window_sync(), fresh).empty(),
            "with the name a new session has");
}

// A merge kept: over a restart nothing comes back and nothing is sent again (fixtures 03 and 05).
void restart_keeps_the_merge(const char* root) {
    Rig r(root);
    const auto first = r.shown();
    const auto second = r.another();
    r.type("one");
    require(r.desktop->pump_until([&] { return r.snap(second).open_turn != 0; }), "the AI works");
    r.type("/merge");
    require(r.desktop->pump_until([&] { return r.open_sessions().size() == 1; }), "merged");
    const auto merged = r.shown();
    const auto prompts_before = r.prompts.size();
    r.reopen();
    require(r.shown() == merged && r.open_sessions().size() == 1, "the merged session is still the one");
    require(!r.is_open(first) && !r.is_open(second), "the sources stay archived over a restart");
    require(r.desktop->pump_until([&] { return r.listed().size() == 2; }), "and still listed");
    require(r.prompts.size() == prompts_before, "nothing is sent again");
    r.answer = true;
    r.type("again");
    require(r.desktop->pump_until([&] { return r.prompts.size() == prompts_before + 1; }),
            "the merged session goes on");
}

// A merge the server did not finish: at the next start its sources come back and what its stops dropped is queued
// again, exactly once (fixtures 03 and 04). The record below is what a merge writes before it archives anything.
void unfinished_merge_gives_back_once(const char* root) {
    Rig r(root);
    const auto first = r.shown();
    const auto second = r.another();
    r.type("one");
    require(r.desktop->pump_until([&] { return r.snap(second).open_turn != 0; }), "the AI works");
    r.type("two");
    require(r.snap(second).queue.size() == 1, "one waits");
    // Archive both, as a merge does after its stops; the queued prompt is listed, not kept.
    r.act(sync::kCmdSessionClose, second);
    require(r.desktop->pump_until([&] { return !r.is_open(second); }), "the busy one is archived");
    r.act(sync::kCmdSessionClose, first);
    // Plant the unfinished record, then restart: settling it is the merge's failure path.
    engine::MergeRecord record;
    record.phase = engine::MergePhase::Merging;
    record.ai = "alpha";
    record.new_id = 0;
    record.sources = {{first, false, {}}, {second, true, {"two"}}};
    const auto planted = r.server->store().transact([&](store::Transaction& tx) {
        return tx.put(engine::kMergeRecordKind, engine::merge_record_key(7), engine::encode_merge_record(record));
    });
    require(planted.is_ok(), "the unfinished merge is planted");
    const auto fresh = r.shown();
    r.reopen();
    require(r.desktop->pump_until([&] { return r.is_open(first) && r.is_open(second); }),
            "the failure loads every archived session back");
    require(r.snap(second).queue.size() == 1 && r.snap(second).queue.front().text == "two",
            "what its stop dropped is queued again");
    const auto said = r.last_entry(first);
    require(said.find("The merge could not finish") != std::string::npos, "the failure is said");
    require(said.find("alpha." + std::to_string(second)) != std::string::npos, "naming the work it stopped");
    require(said.find("queued again") != std::string::npos, "and what was queued again");
    const auto open = r.open_sessions().size();
    r.reopen();
    require(r.snap(second).queue.size() == 1, "a restart gives nothing back a second time");
    require(r.open_sessions().size() == open, "and opens nothing again");
    (void)fresh;
}

// Archiving the merged session revives nothing: its sources stay archived over a restart (fixture 05).
void archiving_the_pass_revives_nothing(const char* root) {
    Rig r(root);
    const auto first = r.shown();
    const auto second = r.another();
    r.type("one");
    require(r.desktop->pump_until([&] { return r.snap(second).open_turn != 0; }), "the AI works");
    r.type("/merge");
    require(r.desktop->pump_until([&] { return r.open_sessions().size() == 1; }), "merged");
    const auto merged = r.shown();
    r.act(sync::kCmdSessionClose, merged);
    const auto fresh = r.shown();
    require(fresh != merged, "a fresh session is left");
    r.reopen();
    require(!r.is_open(first) && !r.is_open(second) && !r.is_open(merged), "no source comes back");
    require(r.open_sessions().size() == 1 && r.is_open(fresh), "only the fresh session is open");
    require(r.desktop->pump_until([&] { return r.listed().size() == 3; }), "all three stay listed");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
            misuse_says_how(argv[1]);
        merge_stops_busy(argv[1]);
        close_all_drops_the_queue(argv[1]);
        restart_keeps_the_merge(argv[1]);
        unfinished_merge_gives_back_once(argv[1]);
        archiving_the_pass_revives_nothing(argv[1]);
        std::cout << "desktop merge close all: 6/6 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
