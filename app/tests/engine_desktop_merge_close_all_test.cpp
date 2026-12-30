// /merge and /close all, typed (rows D3, v1.0.80 docs/merge.md; fixtures tests/fixtures/v1-parity/merge-close/):
// every session of the AI is stopped first and archived at once, never waited on, and one session is left.
// A restart finishes what a merge left behind: its sources come back and what its stops dropped is queued again,
// once. Archiving the merged session revives nothing. Through the real window and server, with mock drivers.
#include "desktop_test_harness.h"
#include "app/engine/merge_record.h"
#include "app/sync/picker_info.h"
#include "app/sync/prompt_outbox.h"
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
    bool hold_pass = false;             // while set, the summary pass is not answered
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
        if (line.find("--- the merged transcript ---") != std::string_view::npos) {
            if (hold_pass) return {make_text_delta("working ")};
            return {make_text_delta("Standing work stands thus."), kResult};
        }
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
    std::uint64_t pass_session() const {
        for (const auto& sid : server->drivers().session_ids()) {
            const auto held = server->store().get(sync::kKindSessionName, sid);
            if (held && std::string(held->value.begin(), held->value.end()) == "merge summary") {
                const auto* snap = server->drivers().session(sid);
                if (snap != nullptr && !snap->closed) return std::stoull(sid);
            }
        }
        return 0;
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

// Misuse is the window's: the line saying so stands under the conversation (the window's own words, as the
// server's backstop in workspace.star says the same), the draft stays, and nothing is sent or merged.
void misuse_says_how(const char* root) {
    Rig r(root);
    const auto only = r.shown();
    namespace ci = nexus::core::interface;
    const auto press_enter = [&] {
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        r.desktop->window().route_input(enter);
        r.desktop->pump();
    };
    const auto type = [&](const std::string& text) {
        r.desktop->select(r.desktop->tab("alpha"));
        ci::Input typed;
        typed.kind = ci::InputKind::text;
        typed.text = text;
        r.desktop->window().route_input(typed);
    };
    const auto clear_draft = [&] { r.desktop->shell().draft_for_session(only).text.clear(); };
    type("/merge extra");
    press_enter();
    require(r.desktop->shell().problem_lines().of(only).find("Use /merge on its own") != std::string::npos,
            "the /merge usage is said");
    require(r.desktop->shell().draft_for_session(only).text == "/merge extra", "and the draft stays");
    clear_draft();
    type("/close all extra");
    press_enter();
    require(r.desktop->shell().problem_lines().of(only).find("but all") != std::string::npos,
            "the /close all usage is said");
    require(r.desktop->shell().draft_for_session(only).text == "/close all extra", "and that draft stays too");
    clear_draft();
    require(r.open_sessions().size() == 1 && r.prompts.empty(), "misuse merges and sends nothing");
}

// /merge (fixture 01): a busy session is stopped first, then archived with the rest; never waited on, never refused
// for busyness; its queue is dropped; one merged session named "merged" is left, opening with the v1 words.
void merge_stops_busy(const char* root) {
    Rig r(root);
    const auto first = r.shown();
    const auto second = r.another();
    // Ranked, not templated: the merged session runs at the highest model found, and its effort falls to the
    // harness's default (no catalog in this rig can prove "high" at or above it). The tab's own session names
    // sonnet/high, so opus/default proves the ranking overrode the template.
    r.act(sync::kCmdSessionSetModel, first, "opus");
    r.act(sync::kCmdSessionSetModel, second, "sonnet");
    r.act(sync::kCmdSessionSetEffort, second, "high");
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
    require(r.prompts.size() == prompts_before + 2, "the summary prompt and the opening are sent");
    for (const auto& line : r.prompts) {
        if (line.find("--- the merged transcript ---") != std::string::npos) continue;
        require(line.find("two") == std::string::npos, "what waited was never sent but in the pass");
    }
    require(r.snap(merged).config.model == "opus", "the ranking chose the highest model");
    require(r.snap(merged).config.effort.empty(), "the effort fell to the harness's default");
    require(!r.server->bus().stopped("alpha"), "the merge stops no AI");
    require(sync::read_replicated_session_name(*r.desktop->window_sync(), merged) == "merged",
            "the new session is named merged");
    const auto opening = "You are alpha." + std::to_string(merged) +
                         ". You have now merged into one session, from alpha." + std::to_string(first) + ", alpha." +
                         std::to_string(second) + ".";
    require(r.prompts.back().find(opening) != std::string::npos, "its AI gets the v1 opening");
    require(r.prompts.back().find("Standing work stands thus.") != std::string::npos,
            "the opening carries the one summary pass");
    require(r.prompts.back().find("this session is named") != std::string::npos, "and how it is named");
    require(r.last_entry(merged) == "Merging alpha." + std::to_string(first) + ", alpha." + std::to_string(second) + ".",
            "the merge is marked");
    require(r.desktop->pump_until([&] { return r.listed().size() == 3; }),
            "both sources and the answered pass are listed archived");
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
                r.last_entry(fresh) == "Closed all: alpha." + std::to_string(first) + ", alpha." +
                                           std::to_string(second) + ".",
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
    // The merge is done; its session's turn is over before the restart, so what a restart tells an open turn
    // (the RETURNED re-entry, the stock restart behavior) is not mistaken for the merge sending again.
    r.act(sync::kCmdSessionStop, merged);
    require(r.snap(merged).open_turn == 0, "the merged session's turn is over before the restart");
    const auto prompts_before = r.prompts.size();
    r.reopen();
    require(r.shown() == merged && r.open_sessions().size() == 1, "the merged session is still the one");
    require(!r.is_open(first) && !r.is_open(second), "the sources stay archived over a restart");
    require(r.desktop->pump_until([&] { return r.listed().size() == 3; }), "sources and pass still listed");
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
    // What the stop dropped is given back: the restored session carries it again, in its queue or in the turn
    // that the restart owes it (the stock RETURNED re-entry). Either way it reaches the AI exactly once.
    const auto twos = [&] {
        std::size_t n = 0;
        for (const auto& line : r.prompts)
            if (line.find("two") != std::string::npos) ++n;
        for (const auto& q : r.snap(second).queue)
            if (q.text == "two") ++n;
        return n;
    };
    require(r.desktop->pump_until([&] { return twos() == 1; }), "what its stop dropped is queued again");
    const auto said = r.last_entry(first);
    require(said.find("The merge could not finish") != std::string::npos, "the failure is said");
    require(said.find("alpha." + std::to_string(second)) != std::string::npos, "naming the work it stopped");
    require(said.find("queued again") != std::string::npos, "and what was queued again");
    const auto open = r.open_sessions().size();
    r.reopen();
    require(r.desktop->pump_until([&] { return r.is_open(first) && r.is_open(second); }), "still back");
    require(twos() == 1, "a restart gives nothing back a second time");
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
    require(r.desktop->pump_until([&] { return r.listed().size() == 4; }), "all four stay listed");
}

// A prompt typed while the pass runs waits for the opening and goes after it, in order (v1 docs/merge.md: held
// prompts). The pass is held open for the wait.
void merge_holds_prompts_for_the_opening(const char* root) {
    Rig r(root);
    r.hold_pass = true;
    const auto first = r.shown();
    const auto second = r.another();
    r.type("one");
    require(r.desktop->pump_until([&] { return r.snap(second).open_turn != 0; }), "the AI works");
    r.type("/merge");
    require(r.desktop->pump_until([&] {
                return std::any_of(r.prompts.begin(), r.prompts.end(), [](const std::string& line) {
                    return line.find("--- the merged transcript ---") != std::string::npos;
                });
            }),
            "the pass was sent its prompt");
    const auto pass = r.pass_session();
    require(pass != 0 && r.snap(pass).open_turn != 0, "the pass is running");
    // The prompt goes to the merged session: the person looks at its tab, as v1's merged session opens in the
    // tab. (The pass runs in a session of its own meanwhile; the tab leaves it when it is archived.)
    std::uint64_t merged = 0;
    for (const auto& sid : r.server->drivers().session_ids()) {
        const auto* snap = r.server->drivers().session(sid);
        if (snap == nullptr || snap->closed || sid == std::to_string(first) || sid == std::to_string(second) ||
            sid == std::to_string(pass))
            continue;
        merged = std::stoull(sid);
    }
    require(merged != 0, "one merged session is left");
    require(r.desktop->shell()
                .select_session(r.desktop->tab("alpha").tab_id, merged, 0)
                .is_ok(),
            "the tab shows the merged session");
    r.type("later");
    require(r.desktop->pump_until([&] {
                return r.last_entry(r.shown()).find("waits and will go after the opening") != std::string::npos;
            }),
            "the prompt waits, said");
    for (const auto& line : r.prompts) require(line.find("later") == std::string::npos, "never sent while held");
    // Releasing the hold answers the pass the way the mock answers any other turn: the held pass has no new
    // write coming, so its summary is enqueued to its driver, the last one the mock spawned for the AI.
    r.hold_pass = false;
    r.host.enqueue_stdout("alpha", make_text_delta("Standing work stands thus."));
    r.host.enqueue_stdout("alpha", kResult);
    require(r.desktop->pump_until([&] { return r.open_sessions().size() == 1; }), "the pass answered and archived");
    require(r.snap(r.shown()).queue.size() == 1 && r.snap(r.shown()).queue.front().text == "later",
            "held prompts go after the opening, in order");
    (void)first;
}

// /clear in the merged session ends the merge with no summary; the session is cleared and goes on (v1 docs/merge.md).
void clear_ends_the_merge(const char* root) {
    Rig r(root);
    r.hold_pass = true;
    const auto first = r.shown();
    const auto second = r.another();
    r.type("one");
    require(r.desktop->pump_until([&] { return r.snap(second).open_turn != 0; }), "the AI works");
    r.type("/merge");
    require(r.desktop->pump_until([&] {
                return std::any_of(r.prompts.begin(), r.prompts.end(), [](const std::string& line) {
                    return line.find("--- the merged transcript ---") != std::string::npos;
                });
            }),
            "the pass was sent its prompt");
    const auto pass = r.pass_session();
    require(pass != 0, "the pass is running");
    std::uint64_t merged = 0;
    for (const auto& sid : r.server->drivers().session_ids()) {
        const auto* snap = r.server->drivers().session(sid);
        if (snap == nullptr || snap->closed || sid == std::to_string(first) || sid == std::to_string(second) ||
            sid == std::to_string(pass))
            continue;
        merged = std::stoull(sid);
    }
    require(merged != 0, "one merged session is left");
    require(r.desktop->shell()
                .select_session(r.desktop->tab("alpha").tab_id, merged, 0)
                .is_ok(),
            "the tab shows the merged session");
    r.type("/clear");
    require(r.desktop->pump_until([&] { return r.open_sessions().size() == 1; }), "the pass is gone");
    require(r.snap(merged).transcript.empty(), "the session is cleared and goes on");
    require(!r.is_open(first) && !r.is_open(second), "the sources stay archived");
    r.hold_pass = false;
    r.reopen();
    require(r.open_sessions().size() == 1 && r.is_open(merged), "a restart changes nothing");
    require(!r.is_open(first) && !r.is_open(second), "nothing comes back");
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
        merge_holds_prompts_for_the_opening(argv[1]);
        clear_ends_the_merge(argv[1]);
        std::cout << "desktop merge close all: 8/8 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
