// A session closed by its key, loaded back, and put on another account, through the real window and server (rows 4.12 and
// 4.15, piece D3; app/engine/session_life.cpp).
#include "desktop_test_harness.h"
#include "app/engine/claude_usage.h"
#include "app/sync/picker_info.h"
#include "app/sync/session_action.h"
#include "app/sync/session_info.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace fs = std::filesystem;
namespace ci = nexus::core::interface;

constexpr char kResult[] = R"({"type":"result","subtype":"success","is_error":false,"result":"done"})";
#if defined(__APPLE__)
constexpr auto kCommand = ci::mod::super;
#else
constexpr auto kCommand = ci::mod::alt;
#endif
constexpr std::uint32_t kEnter = 13;
constexpr std::uint32_t kEscape = 27;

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

bool composer_unsent(const window::DraftState& draft) { return window::composer::unsent(draft); }

struct Rig {
    Scratch state{"nexus-session-life"};
    fs::path game = state.path / "game";
    bool answer = false;                // whether each prompt's turn ends at once
    bool ready = false;                 // whether a driver answers its start
    std::vector<std::string> prompts;   // the lines the drivers were given
    PerSessionMockHost host{[this](const std::string&, std::string_view line) -> std::vector<std::string> {
        if (line.find("\"interrupt\"") != std::string_view::npos) return {kResult};
        if (ready && line.find("\"subtype\":\"initialize\"") != std::string_view::npos) {
            const std::string key = "\"request_id\":\"";
            const auto at = line.find(key);
            const std::string id(line.substr(at + key.size(), line.find('"', at + key.size()) - at - key.size()));
            return {R"({"type":"control_response","response":{"subtype":"success","request_id":")" + id + R"(","response":{}}})"};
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
    // The provider's word on what an account has left: how often it was asked.
    struct Usage final : engine::UsageEndpoint {
        std::atomic<int> asked{0};
        Answer usage(const vault::SecretBytes&, const std::atomic<bool>&) override {
            ++asked;
            return {200, R"({"five_hour":{"utilization":12.0}})", {}};
        }
    };
    std::shared_ptr<Usage> usage = std::make_shared<Usage>();

    explicit Rig(const char* repo_root) {
        write_roster_fixtures(state.path, R"({"version":2,"ais":[)"
                                          R"({"name":"alpha","accounts":["fixture","home","code"],"admin":true},)"
                                          R"({"name":"beta","accounts":["fixture","paid"]}]})");
        const auto dir = state.path / "nexus-config";
        write_fixture(dir / "accounts.json",
                      R"({"version":3,"owner":"pat","accounts":[)"
                      R"({"name":"fixture","provider":"claude","billing":"subscription"},)"
                      R"({"name":"home","provider":"claude","billing":"subscription","label":"Home","email":"pat@example.com"},)"
                      R"({"name":"code","provider":"codex","billing":"subscription"},)"
                      R"({"name":"paid","provider":"claude","billing":"api"},)"
                      R"({"name":"other","provider":"claude","billing":"subscription"}]})");
        store_claude_fixture_tokens(dir);
        fs::create_directories(game);
        fs::copy(fs::path(repo_root) / "scripts", game / "scripts", fs::copy_options::recursive);
        config.state_dir = state.path.string();
        config.game_dir = game.string();
        config.day1_bridge_nova_clis = false;
        config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d3";
        config.clock_override = &clock;
        config.driver_process_host_override = &host;
        config.claude_usage_endpoint_override = usage;
        config.local_roster_window = true;
        open();
    }
    ~Rig() { desktop.reset(); }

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
        return snap(sid).transcript.empty() ? "" : snap(sid).transcript.back().text;
    }
    std::uint64_t shown() const { return desktop->tab("alpha").session_id; }
    std::vector<std::uint64_t> open_sessions() const {
        const auto* ids = desktop->shell().tab_sessions(desktop->tab("alpha").tab_id);
        return ids ? *ids : std::vector<std::uint64_t>{};
    }
    // The tab shows its AI's newest session, and the server has it: not the page of one on its way.
    bool shows_the_newest_of(std::size_t open) const {
        return open_sessions().size() == open && shown() == open_sessions().front() &&
               server->drivers().session(std::to_string(shown())) != nullptr;
    }
    bool is_open(std::uint64_t sid) const {
        const auto ids = open_sessions();
        return std::find(ids.begin(), ids.end(), sid) != ids.end();
    }
    void press(std::uint32_t key_sym, std::uint32_t modifiers = 0) {
        ci::Input key;
        key.kind = ci::InputKind::key_down;
        key.key_sym = key_sym;
        key.modifiers = modifiers;
        desktop->window().route_input(key);
        require(desktop->window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
    }
    void type(const std::string& text) {
        ci::Input in;
        in.kind = ci::InputKind::text;
        in.text = text;
        desktop->window().route_input(in);
        require(desktop->window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
    }
    // Enter holds it, and Enter again sends what is held.
    void send(const std::string& text) {
        type(text);
        press(kEnter);
        press(kEnter);
    }
    void put_file(const char* name) {
        window::QuotedImageRef file;
        file.path = name;
        file.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(5, std::uint8_t{'n'});
        desktop->shell().draft_for_session(desktop->window().shown_session()).quoted_images = {file};
    }
    // A message to the other AI whose file goes up until the link lets it: what it answers with.
    std::uint64_t other_ai_uploads() {
        desktop->link().hold_window_to_server(sync::kChannelBlob, true);
        desktop->select(desktop->tab("beta"));
        const auto beta = desktop->tab("beta").session_id;
        put_file("other.txt");
        send("for the other one");
        desktop->select(desktop->tab("alpha"));
        require(desktop->window().draft_upload_pending(beta), "the other AI's file goes up");
        return beta;
    }
    bool given(const char* text) const {
        return std::any_of(prompts.begin(), prompts.end(), [&](const auto& line) { return line.find(text) != std::string::npos; });
    }
    const window::DraftState& draft(std::uint64_t sid) const { return desktop->shell().draft_for_session(sid); }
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
};

// Command-W asks over a session with work in it, archives one with none at once, and a load brings it back whole.
void closed_and_loaded(const char* root) {
    Rig r(root);
    const auto first = r.shown();
    const auto second = r.another();
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "one");
    require(r.desktop->pump_until([&] { return r.snap(second).open_turn != 0; }), "the AI works");
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "two");
    require(r.snap(second).queue.size() == 1, "one waits");

    r.press('w', kCommand);
    require(r.desktop->shell().archive_question_open(), "work in it: the person is asked");
    r.press(kEscape);
    r.desktop->pump();
    require(r.is_open(second), "no is no");
    r.press('w', kCommand);
    r.press(kEnter);
    require(r.desktop->pump_until([&] { return !r.is_open(second); }), "yes archives it");
    require(r.shown() == first, "the tab shows the AI's other session");
    require(!r.snap(second).driver_alive && r.snap(second).open_turn == 0 && r.snap(second).queue.empty(),
            "its driver is ended and nothing waits");
    require(!r.snap(first).stopped_by_person, "one tab of several closed stops no AI");
    require(r.prompts.size() == 1, "what waited was not sent");
    // Command-L's list has it, by its first prompt, and what is picked from the list is what is loaded.
    const auto listed = [&] { return sync::read_replicated_archived_sessions(*r.desktop->window_sync(), "alpha"); };
    require(r.desktop->pump_until([&] { return listed().size() == 1; }), "the archived session is listed");
    require(listed()[0].session_id == second, "it, and no other");

    // Nothing may be asked of it but the load.
    r.act(sync::kCmdSessionSetModel, second, "opus");
    require(r.snap(second).config.model.empty(), "an archived session takes no other act");

    // Over a restart it is still archived; loaded, the tab in front shows it, with what waited said and not sent.
    r.reopen();
    require(!r.is_open(second) && r.shown() == first && listed().size() == 1, "still archived, and listed");
    require(r.desktop->window().load_session(listed()[0].session_id).is_ok(), "ask for it");
    require(r.desktop->window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
    require(r.desktop->window().tick_window_sync().is_ok(), "the load is sent");
    r.server->pump_sync();
    r.desktop->link().drop_channel_queues(sync::kChannelCmd);
    r.desktop->window_sync()->on_link_reconnected();
    require(r.desktop->pump_until([&] { return r.shown() == second; }), "the tab shows it, its answer lost on the way");
    r.desktop->pump();
    require(listed().empty(), "an open session is not in the list");
    const auto said = r.last_entry(second);
    require(said == "Not sent: these prompts were waiting when this session was archived; send again any you still want:"
                    "\n\u2022 two", "what waited is said");
    require(r.prompts.size() == 1 && r.is_open(first), "and nothing is sent");
    const auto entries = r.snap(second).transcript.size();
    r.act(sync::kCmdSessionLoad, second);
    require(r.snap(second).transcript.size() == entries, "a load of an open session changes nothing");
    r.answer = true;
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "three");
    require(r.desktop->pump_until([&] { return r.prompts.size() == 2 && r.snap(second).open_turn == 0; }), "it works again");

    // No work in it: no question.
    const auto third = r.another();
    r.press('w', kCommand);
    require(!r.desktop->shell().archive_question_open(), "nothing in it: nothing asked");
    require(r.desktop->pump_until([&] { return !r.is_open(third); }), "and it is archived");

    // A session no window was given, and one of nobody's.
    r.act(sync::kCmdSessionLoad, second + 1000);
    require(r.open_sessions().size() == 2, "nothing was made of it");
}

// A session lit in the menu that no tab has shown is judged by what the server holds of it; and a close leaves a restart,
// and the wait for the person after one, as they are.
void closed_from_elsewhere(const char* root) {
    Rig r(root);
    const auto first = r.shown();
    const auto second = r.another();
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "one");
    require(r.desktop->pump_until([&] { return r.snap(second).open_turn != 0; }), "the AI works");
    r.reopen();     // a window that has shown the first alone since it opened
    require(r.desktop->shell().select_session(r.desktop->tab("alpha").tab_id, first, 0).is_ok(), "the first is shown");
    r.desktop->pump();
    r.desktop->shell().archive_lit_session(second);
    window::KeyEvent close{window::KeyCode::CharW};
    close.super_or_cmd = true;
    (void)r.desktop->shell().key_press(close, 0);
    require(r.desktop->shell().archive_question_open(), "work in it, never shown here: the person is asked");
    r.press(kEscape);
    r.desktop->pump();

    // Both start again; the second is closed before the first is seen alive. It is heard of all the same: here, that it
    // never came up.
    r.answer = true;
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "/restart");
    r.act(sync::kCmdSessionClose, second);
    require(!r.is_open(second) && r.last_entry(first).find("the start failed") == std::string::npos, "closed, the restart under way");
    require(r.desktop->pump_until([&] {
                r.clock.advance(5000);
                return r.last_entry(first).find("the start failed") != std::string::npos;
            }), "the close gave up no restart");
}

// Ready after a restart, an AI waits for the person: another AI's message waits with it, in whichever session is left.
void closed_while_waiting(const char* root) {
    Rig r(root);
    r.ready = true;
    const auto first = r.shown();
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "/restart");
    require(r.desktop->pump_until([&] { return r.server->bus().awaiting_person("alpha"); }), "ready, and waiting");
    const auto second = r.another();
    bus::SendRequest mail;
    mail.from_session = r.desktop->tab("beta").session_id;
    mail.to = "alpha";
    mail.subject = "news";
    mail.body = "an update";
    require(r.server->bus().send(mail).status.ok, "beta writes");
    r.desktop->pump();
    r.act(sync::kCmdSessionClose, first);
    r.desktop->pump(24);
    require(!r.is_open(first) && r.snap(second).open_turn == 0 && r.prompts.empty(), "the message still waits for the person");
    r.answer = true;
    r.desktop->select(r.desktop->tab("alpha"));
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "go on");
    require(r.desktop->pump_until([&] { return r.prompts.size() >= 2; }), "and comes once they have prompted");
}

// Command-W, and words entered before the server has heard of it: they are not the closed session's to lose, but held in the
// prompt of the one the tab shows then, with why.
void entered_behind_a_close(const char* root) {
    for (const bool with_file : {false, true}) {
        Rig r(root);
        r.answer = true;
        const auto first = r.shown();
        const auto second = r.another();
        r.desktop->pump();
        if (with_file) r.desktop->link().set_outage(true);
        require(r.shown() == second, "the second is in view");
        const auto given = r.prompts.size();
        r.press('w', kCommand);
        require(!r.desktop->shell().archive_question_open() && r.shown() == second, "nothing asked, and still in view");
        if (with_file) {
            window::QuotedImageRef notes;
            notes.path = "notes.txt";
            notes.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(5, std::uint8_t{'n'});
            r.desktop->shell().draft_for_session(second).quoted_images = {notes};
        }
        r.send("one more thing");
        if (with_file) {
            r.desktop->link().set_outage(false);
            r.desktop->window_sync()->on_link_reconnected();
        }
        require(r.desktop->pump_until([&] { return !r.is_open(second) && r.shown() == first; }, 400), "it is closed");
        require(r.desktop->pump_until([&] { return r.draft(first).held_text == "one more thing"; }, 400), "the words are held in the one in view");
        require(r.draft(first).quoted_images.size() == (with_file ? 1u : 0u), "and the file");
        require(!r.desktop->shell().problem_lines().of(first).empty(), "with why");
        r.desktop->pump(20);
        require(r.prompts.size() == given && !composer_unsent(r.draft(second)), "nothing was given, and they are in one place");
    }
}

// The AI's last session: a fresh one is there, and the AI is stopped until the person prompts it.
void the_last_one(const char* root) {
    Rig r(root);
    const auto only = r.shown();
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "one");
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "two");
    // The words are the game's, changed while nexus runs.
    edit(r.game / "scripts/policy/session_life.star", "Not sent: these prompts were waiting", "Left behind: these were waiting");
    bool changed = false;
    require(r.server->reload_starlark_if_changed(&changed).ok && changed, "the edited script is taken");
    r.act(sync::kCmdSessionClose, only);     // Command-W on it only clears it (typed_new_and_close)
    require(r.desktop->pump_until([&] { return r.shown() != only && !r.is_open(only); }), "it is archived");
    const auto fresh = r.shown();
    require(r.open_sessions().size() == 1 && r.snap(fresh).transcript.empty(), "one fresh session is left");
    require(r.last_entry(only).rfind("Left behind: these were waiting", 0) == 0, "said in the edited words");
    require(r.server->bus().stopped("alpha"), "the AI is stopped");
    r.answer = true;
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "again");
    require(r.desktop->pump_until([&] { return r.snap(fresh).transcript.size() == 2; }), "the person's prompt starts it");
    require(!r.server->bus().stopped("alpha"), "and ends the stop");
    require(r.desktop->tab("beta").session_id != 0, "the other AI is as it was");
    // Loaded, and closed as the last one a second time: a fresh one is there again.
    r.act(sync::kCmdSessionLoad, only);
    r.act(sync::kCmdSessionClose, fresh);
    require(r.open_sessions() == std::vector<std::uint64_t>{only}, "the first is the last again");
    r.act(sync::kCmdSessionClose, only);
    require(r.desktop->pump_until([&] { return !r.is_open(only) && r.open_sessions().size() == 1; }), "archived again");
    require(r.shown() != only && r.shown() != fresh && r.snap(r.shown()).transcript.empty(), "with another fresh one");
}

// Another of the AI's accounts, from the next turn on; it stays over a restart, and a new session starts on it.
void another_account(const char* root) {
    Rig r(root);
    const auto sid = r.shown();
    const auto info = [&] {
        sync::SessionInfoRecord rec;
        const auto held = r.desktop->window_sync()->get(sync::kKindSessionInfo, std::to_string(sid));
        require(held && sync::decode_session_info_record(held->value, rec), "the window has the session's facts");
        return rec.account;
    };
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "one");
    require(r.desktop->pump_until([&] { return r.snap(sid).open_turn != 0; }), "the AI works");
    const auto spawned = r.host.spawned_specs().size();
    r.act(sync::kCmdSessionSetAccount, sid, "home");
    require(r.last_entry(sid) == "Switched to pat@example.com (Home)", "the switch is said");
    require(r.snap(sid).transcript.back().account_email_end == std::string_view("Switched to pat@example.com").size(), "marked where the email ends");
    require(info() == "home" && r.snap(sid).config.account == "fixture", "shown at once, and the turn goes on");
    require(r.host.spawned_specs().size() == spawned && r.snap(sid).open_turn != 0, "nothing is cut");
    require(r.desktop->pump_until([&] { return r.usage->asked == 1; }), "and what is left of the one chosen is asked for, once");
    r.host.enqueue_stdout("alpha", kResult);
    require(r.desktop->pump_until([&] { return r.snap(sid).config.account == "home"; }), "taken at its end");
    r.answer = true;
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "two");
    require(r.desktop->pump_until([&] { return r.prompts.size() == 2; }), "the next prompt goes");
    require(r.host.spawned_specs().size() == spawned + 1, "to a driver of the new account's");

    const struct {
        const char* choice;
        const char* why;
    } refused[] = {
        {"other", "other is not one of alpha's accounts"},
        {"code", "no Codex program to run code with"},
        {"+sideways", "no account command sideways"},
    };
    for (const auto& c : refused) {
        r.act(sync::kCmdSessionSetAccount, sid, c.choice);
        require(r.last_entry(sid).find(c.why) != std::string::npos, "the refusal is said");
        require(r.snap(sid).config.account == "home" && !r.snap(sid).next_account, "and changes nothing");
    }

    r.reopen();
    require(r.snap(sid).config.account == "home", "the server opens again with the account the person chose");
    require(r.snap(r.another()).config.account == "home", "and a new session is on it");
    r.act(sync::kCmdSessionSetAccount, sid, "+previous");
    require(r.snap(sid).config.account == "fixture", "a step back in the AI's accounts");
    const auto& lines = r.snap(sid).transcript;
    const auto back = std::find_if(lines.rbegin(), lines.rend(), [](const auto& l) { return l.text == "Switched to fixture"; });
    require(back != lines.rend() && back->account_email_end == std::string_view("Switched to ").size(),
            "with no email, marked where the label starts");
    require(r.snap(sid).account_pinned && info() == "fixture", "one that was named is stayed on");
    r.act(sync::kCmdSessionSetAccount, sid, "home");
    r.act(sync::kCmdSessionSetAccount, sid, "!auto");
    require(!r.snap(sid).account_pinned && r.snap(sid).config.account == "fixture", "auto: the first subscription, and the server chooses from there");
    r.act(sync::kCmdSessionSetAccount, sid, "!auto");
    require(!r.snap(sid).account_pinned && r.snap(sid).config.account == "fixture", "said again it changes nothing");
}

// What an account is billed by, and the limit that goes with it, are the session's as soon as it is on it.
void an_account_billed_by_use(const char* root) {
    Rig r(root);
    const auto sid = r.desktop->tab("beta").session_id;
    require(r.snap(sid).config.limited && !r.snap(sid).config.api_billed, "an AI the files do not say otherwise of is limited");
    r.act(sync::kCmdSessionSetAccount, sid, "paid");
    require(r.snap(sid).config.account == "paid" && r.snap(sid).config.limited && r.snap(sid).config.api_billed, "billed by use at once");
    r.act(sync::kCmdSessionSetAccount, sid, "fixture");
    require(r.snap(sid).config.limited && !r.snap(sid).config.api_billed, "and not once it is back");
}

// What is pressed after Command-N is meant for the new session, however long the server takes to make it: nothing of it
// reaches the one that was in view (v1.0.80 src/sync/mirror.h awaitNewShown, closeNewPage; src/frame_host.cpp sendAfterCreate).
void pressed_before_it_is_made(const char* root) {
    Rig r(root);
    const auto old = r.shown();
    r.type("kept here");
    r.press('n', kCommand);
    // No server has heard of it yet.
    require(r.shown() != old, "its page is in view at once");
    require(r.draft(r.shown()).text.empty(), "with an empty prompt");
    r.send("for the new one");
    r.type("still typed");
    require(r.draft(old).text == "kept here" && r.draft(old).held_text.empty(), "the old session's prompt is as it was");
    require(r.desktop->pump_until([&] { return r.shows_the_newest_of(2); }), "it is made");
    const auto made = r.shown();
    require(r.desktop->pump_until([&] { return r.snap(made).queue.size() == 1; }), "what was sent went to it");
    require(r.snap(made).queue.front().text == "for the new one", "as it was typed");
    require(r.prompts.size() == 1 && r.prompts[0].find("Let's begin") != std::string::npos, "after its opening");
    require(r.draft(made).text == "still typed", "and what was not sent is in its prompt");
    require(r.snap(old).transcript.empty() && r.snap(old).queue.empty() && r.snap(old).open_turn == 0 &&
                r.draft(old).text == "kept here", "nothing reached the old one");

    // Command-W on the page: closed at the press, nothing asked, and the session is archived when it comes.
    r.press('n', kCommand);
    require(r.shown() != made && r.shown() != old, "another page");
    r.send("never sent");
    r.press('w', kCommand);
    require(!r.desktop->shell().archive_question_open() && r.shown() == made, "the page is gone, the session before it in view");
    require(r.draft(made).held_text == "never sent" && r.draft(made).text == "still typed", "what was entered there is held");
    require(r.desktop->pump_until([&] {
                return sync::read_replicated_archived_sessions(*r.desktop->window_sync(), "alpha").size() == 1;
            }), "the one that came is archived");
    r.desktop->pump();
    require(r.open_sessions().size() == 2 && r.is_open(old) && r.is_open(made) && r.shown() == made, "and no other is closed");
    require(r.snap(made).queue.size() == 1 && r.snap(old).queue.empty(), "and nothing more was sent");

    // Another session picked before it is made: what was entered is held in that one, and the new one stays behind.
    r.press('n', kCommand);
    r.send("for later");
    require(r.desktop->shell().select_session(r.desktop->tab("alpha").tab_id, old, 0).is_ok(), "the first is picked");
    require(r.desktop->pump_until([&] { return r.open_sessions().size() == 3; }), "it is made");
    r.desktop->pump();
    require(r.shown() == old && r.draft(old).held_text == "for later" && r.draft(old).text == "kept here", "held where the person is");
    require(r.snap(r.open_sessions().front()).queue.empty(), "and not sent");
}

// A stop on the page of a session on its way takes back what was entered there before it, or a message whose file takes longer
// than the stop would go after it, and end it.
void stopped_before_it_is_made(const char* root) {
    Rig r(root);
    const auto old = r.shown();
    r.press('n', kCommand);
    window::QuotedImageRef notes;
    notes.path = "notes.txt";
    notes.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(5, std::uint8_t{'n'});
    r.desktop->shell().draft_for_session(r.shown()).quoted_images = {notes};
    r.send("do not start");
    require(r.draft(r.shown()).held_text.empty() && r.draft(r.shown()).quoted_images.empty(), "it is on its way");
    r.press(kEscape, kCommand);
    require(r.draft(r.shown()).held_text == "do not start" && r.draft(r.shown()).quoted_images.size() == 1, "taken back, in sight");
    require(r.desktop->pump_until([&] { return r.shows_the_newest_of(2); }), "it is made");
    const auto made = r.shown();
    require(made != old && r.desktop->pump_until([&] { return r.server->bus().stopped("alpha"); }), "the AI is stopped");
    for (int i = 0; i < 40; ++i) {
        r.desktop->pump(4);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const auto has = std::count_if(r.prompts.begin(), r.prompts.end(), [](const auto& line) { return line.find("do not start") != std::string::npos; });
    require(has == 0 && r.server->bus().stopped("alpha"), "and stays so: nothing goes after the stop");
    require(r.draft(made).held_text == "do not start" && r.draft(made).quoted_images.size() == 1, "the message is in its prompt");
}

// A command typed on the page while another conversation's file goes up waits for it, and is not lost behind a message with a
// file and a line entered there after it: all go to the session, in the order pressed.
void commands_that_wait_on_its_page(const char* root) {
    Rig r(root);
    r.answer = true;
    const auto old = r.shown();
    const auto put_file = [&] {
        window::QuotedImageRef notes;
        notes.path = "notes.txt";
        notes.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(5, std::uint8_t{'n'});
        r.desktop->shell().draft_for_session(r.shown()).quoted_images = {notes};
    };
    r.desktop->link().hold_window_to_server(sync::kChannelCmd, true);
    put_file();
    r.send("for the old one");
    require(r.desktop->window().draft_upload_pending(old), "its file goes up");
    r.press('n', kCommand);
    r.type("/goal win the match");
    r.press(kEnter);
    require(r.desktop->window().sending_bubbles(r.shown()).size() == 1, "in sight, on its way");
    require(r.desktop->pump_until([&] { return !r.desktop->window().draft_upload_pending(old); }, 400), "it is up, and nothing is made yet");
    put_file();
    r.send("with a file");
    r.send("and a line");
    r.desktop->link().hold_window_to_server(sync::kChannelCmd, false);
    require(r.desktop->pump_until([&] { return r.shows_the_newest_of(2); }), "it is made");
    const auto at = [&](const char* text) {
        const auto found = std::find_if(r.prompts.begin(), r.prompts.end(), [&](const auto& line) { return line.find(text) != std::string::npos; });
        return found - r.prompts.begin();
    };
    const auto all = [&] { return static_cast<std::ptrdiff_t>(r.prompts.size()); };
    require(r.desktop->pump_until([&] { return at("and a line") < all() && at("with a file") < all(); }, 400), "the message and the line have gone");
    r.desktop->pump(20);
    require(at("/goal win the match") < all(), "and so has the command");
    require(at("/goal win the match") < at("with a file") && at("with a file") < at("and a line"), "in the order pressed");

    // Two commands, and a stop between: what was entered before the stop is in the prompt again, with its file, and what came
    // after it goes.
    r.desktop->link().hold_window_to_server(sync::kChannelCmd, true);
    put_file();
    r.send("one more for this one");
    r.press('n', kCommand);
    put_file();
    r.type("/goal stopped one");
    r.press(kEnter);
    r.type("/goal stopped two");
    r.press(kEnter);
    r.type("/stop");
    r.press(kEnter);
    const auto& back = r.draft(r.shown());
    require(back.held_text == "/goal stopped one\n\n/goal stopped two" && back.text.empty() && back.quoted_images.size() == 1, "both are back, with the file");
    r.press('w', kCommand);
    require(r.draft(r.shown()).held_text == "/goal stopped one\n\n/goal stopped two", "and with the page closed, the stop is no words");
    r.desktop->shell().draft_for_session(r.shown()) = {};
    r.press('n', kCommand);
    r.type("/goal first");
    r.press(kEnter);
    r.type("/goal second");
    r.press(kEnter);
    r.desktop->link().hold_window_to_server(sync::kChannelCmd, false);
    require(r.desktop->pump_until([&] { return at("/goal first") < all() && at("/goal second") < all(); }, 400), "two goals go");
    require(at("/goal first") < at("/goal second"), "the earlier one first");
    require(at("stopped one") == all() && at("stopped two") == all(), "and nothing that was stopped");
    r.desktop->pump(20);
    const auto open = r.open_sessions().size();

    // A message with a file there, and before the session comes one with a file to another AI, whose file is still going up
    // when it does: it waits, and the line behind it.
    r.desktop->link().hold_window_to_server(sync::kChannelCmd, true);
    r.press('n', kCommand);
    put_file();
    r.send("second with a file");
    r.send("second line");
    r.desktop->link().hold_window_to_server(sync::kChannelBlob, true);
    r.desktop->select(r.desktop->tab("beta"));
    const auto beta = r.desktop->tab("beta").session_id;
    window::QuotedImageRef other;
    other.path = "other.txt";
    other.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(5, std::uint8_t{'o'});
    r.desktop->shell().draft_for_session(beta).quoted_images = {other};
    r.send("for the other one");
    r.desktop->select(r.desktop->tab("alpha"));
    r.desktop->link().hold_window_to_server(sync::kChannelCmd, false);
    require(r.desktop->pump_until([&] { return r.shows_the_newest_of(open + 1); }), "it is made while that file goes up");
    require(r.desktop->window().draft_upload_pending(beta), "it is still going up");
    require(at("second with a file") == all() && at("second line") == all(), "both wait for it");
    require(r.draft(r.shown()).held_text.empty(), "on their way, not held");
    r.desktop->link().hold_window_to_server(sync::kChannelBlob, false);
    require(r.desktop->pump_until([&] { return at("second line") < all(); }, 400), "they go");
    require(at("second with a file") < at("second line"), "in the order pressed too");
}

// A stop typed on that page goes as soon as the session is there, though another AI's file is still going up, which what is
// entered after it waits for (v1.0.80 src/frame_host.cpp stop and stopAll).
void a_stop_there_waits_for_no_file(const char* root, const char* stop) {
    Rig r(root);
    r.answer = true;
    r.desktop->link().hold_window_to_server(sync::kChannelCmd, true);
    r.press('n', kCommand);
    const auto beta = r.other_ai_uploads();
    r.type(stop);
    r.press(kEnter);
    r.type("/goal after the stop");
    r.press(kEnter);
    r.type("still typed");
    r.desktop->link().hold_window_to_server(sync::kChannelCmd, false);
    require(r.desktop->pump_until([&] { return r.shows_the_newest_of(2); }), "it is made");
    require(r.desktop->pump_until([&] { return r.server->bus().stopped("alpha"); }), "the AI is stopped while the file goes up");
    r.desktop->pump(20);
    require(r.desktop->window().draft_upload_pending(beta) && !r.given("after the stop"), "and what came after it waits");
    r.desktop->link().hold_window_to_server(sync::kChannelBlob, false);
    require(r.desktop->pump_until([&] { return r.given("after the stop"); }, 400), "until the file is up");
    require(r.draft(r.shown()).text == "still typed" && r.draft(r.shown()).held_text.empty(), "the prompt is as it was");
}

// The same once the session is there: what waits for the other AI's file is in the prompt again at a stop, held, its own file
// with it, and never goes; what is typed stays.
void a_stop_gives_back_what_waits(const char* root, bool typed) {
    Rig r(root);
    r.answer = true;
    r.desktop->link().hold_window_to_server(sync::kChannelCmd, true);
    r.press('n', kCommand);
    r.put_file("notes.txt");
    r.type("/goal with a file");
    r.press(kEnter);
    r.type("/goal without");
    r.press(kEnter);
    r.send("and a line");
    const auto beta = r.other_ai_uploads();
    r.desktop->link().hold_window_to_server(sync::kChannelCmd, false);
    require(r.desktop->pump_until([&] { return r.shows_the_newest_of(2); }), "it is made");
    const auto made = r.shown();
    require(r.desktop->window().sending_bubbles(made).size() == 3 && r.draft(made).held_text.empty(), "all three wait");
    r.type(typed ? "/stop" : "still typed");
    if (typed) r.press(kEnter);
    else r.press(kEscape, kCommand);
    const auto back = [&] {
        const auto& d = r.draft(made);
        return d.held_text == "/goal with a file\n\n/goal without\n\nand a line" && d.quoted_images.size() == 1 &&
               d.quoted_images[0].path == "notes.txt" && d.text == (typed ? "" : "still typed");
    };
    require(back() && r.desktop->window().sending_bubbles(made).empty(), "they are back, in the order pressed, with the file");
    require(r.desktop->shell().problem_lines().of(made).empty(), "and no command was cancelled");
    r.desktop->link().hold_window_to_server(sync::kChannelBlob, false);
    require(r.desktop->pump_until([&] { return r.server->bus().stopped("alpha") && r.snap(beta).queue.size() == 1; }, 400), "the AI is stopped, and the other has its message");
    r.desktop->pump(20);
    require(back() && r.server->bus().stopped("alpha"), "and stays so");
    require(!r.given("with a file") && !r.given("/goal without") && !r.given("and a line"), "nothing that was stopped goes");
}

// Two stops on that page, or a stop and the page closed: what the first gave back stands before what came back after it, and
// both before what is held or typed since.
void stopped_twice_before_it_is_made(const char* root, bool closed) {
    Rig r(root);
    const auto old = r.shown();
    r.desktop->link().hold_window_to_server(sync::kChannelCmd, true);
    r.press('n', kCommand);
    r.put_file("first.txt");
    r.type("/goal first");
    r.press(kEnter);
    r.press(kEscape, kCommand);
    require(r.draft(r.shown()).held_text == "/goal first", "the first is back");
    r.type("/goal second");
    r.press(kEnter);
    r.type("held since");
    r.press(kEnter);
    r.type("still typed");
    if (closed) r.press('w', kCommand);
    else r.press(kEscape, kCommand);
    require((r.shown() == old) == closed, "the page is closed, or in view");
    const auto in_order = [&] {
        const auto& d = r.draft(r.shown());
        return d.held_text == "/goal first\n\n/goal second\n\nheld since" && d.text == "still typed" && d.quoted_images.size() == 1;
    };
    require(in_order(), "in the order pressed");
    r.desktop->link().hold_window_to_server(sync::kChannelCmd, false);
    require(r.desktop->pump_until([&] { return r.desktop->window_sync()->pending_command_count() == 0 && (closed || r.shows_the_newest_of(2)); }), "it is made");
    r.desktop->pump(20);
    require(in_order() && !r.given("/goal first") && !r.given("/goal second"), "and still, with nothing sent");
}

// A command that would buy usage is answered at once, by itself: no words of the person's go with it, before it or after.
void a_buying_command_goes_alone(const char* root) {
    Rig r(root);
    r.answer = true;
    const auto sid = r.shown();
    const auto answered = [&](std::size_t times) {
        const auto& said = r.snap(sid).transcript;
        return static_cast<std::size_t>(std::count_if(said.begin(), said.end(), [](const auto& e) { return e.text.rfind("nexus never buys usage", 0) == 0; })) == times;
    };
    r.type("/upgrade now");
    r.press(kEnter);
    r.type("look at the tests");
    r.press(kEnter);
    r.type("/Extra-Usage");
    r.press(kEnter);
    require(r.draft(sid).held_text == "look at the tests" && r.draft(sid).text.empty(), "only the words are held");
    r.press(kEnter);
    require(r.desktop->pump_until([&] { return r.given("look at the tests"); }), "they go to the AI");
    require(r.desktop->pump_until([&] { return answered(2); }), "each command is answered");
    require(!r.given("/upgrade") && !r.given("/Extra-Usage"), "and the AI is given neither");
}

// A new session asked for and closed before it came starts nothing: the AI the person stopped stays so.
// `typed`: by /close confirm; `held`: with a line held on its page, which is held in the old prompt then.
void closed_before_it_is_made(const char* root, bool typed = false, bool held = false) {
    Rig r(root);
    r.answer = true;
    const auto old = r.shown();
    r.act(sync::kCmdSessionStop, old);
    require(r.server->bus().stopped("alpha"), "stopped");
    const auto given = r.prompts.size();
    r.press('n', kCommand);
    require(r.shown() != old, "its page is in view");
    if (held) {
        r.type("a held line");
        r.press(kEnter);
    }
    if (typed) {
        r.type("/close confirm");
        r.press(kEnter);
    } else {
        r.press('w', kCommand);
    }
    const auto words = [&] { return r.draft(old).held_text == (held ? "a held line" : "") && r.draft(old).text.empty(); };
    require(r.shown() == old && words(), "its page is gone, there and then, and what was held is held here");
    require(r.desktop->pump_until([&] {
                return sync::read_replicated_archived_sessions(*r.desktop->window_sync(), "alpha").size() == 1;
            }), "what came is archived");
    r.desktop->pump(20);
    require(r.server->bus().stopped("alpha") && r.prompts.size() == given, "and the AI is stopped still, given nothing");
    require(r.shown() == old && words(), "and the prompt is as it was");
}

// The same from the pick of an archived session on, until it is open again (v1.0.80 src/sync/mirror.h awaitLoadShown).
void pressed_while_it_loads(const char* root) {
    Rig r(root);
    r.config.composer_checkpoint_path = (r.state.path / "composers").string();
    r.reopen();
    const auto first = r.shown();
    const auto second = r.another();
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "one");
    require(r.desktop->pump_until([&] { return r.snap(second).open_turn != 0; }), "the AI works");
    r.type("old words");
    r.act(sync::kCmdSessionClose, second);
    const auto archived = [&] { return sync::read_replicated_archived_sessions(*r.desktop->window_sync(), "alpha").size(); };
    require(r.desktop->pump_until([&] { return r.shown() == first && archived() == 1; }), "archived");
    r.answer = true;
    const auto prompts = r.prompts.size();
    r.type("kept here");
    require(r.desktop->window().load_session(second).is_ok(), "picked");
    require(r.shown() != first && r.draft(r.shown()).text.empty(), "its page is in view at once, its prompt empty");
    window::QuotedImageRef notes;
    notes.path = "notes.txt";
    notes.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(5, std::uint8_t{'n'});
    r.desktop->shell().draft_for_session(r.shown()).quoted_images = {notes};
    r.send("for the loaded one");
    r.type("still typed");
    require(r.draft(first).text == "kept here" && r.draft(first).held_text.empty(), "the old prompt is as it was");
    require(r.desktop->pump_until([&] { return r.shown() == second && r.prompts.size() == prompts + 1; }, 400), "it is open, and has what was sent");
    r.desktop->pump();
    const auto& said = r.snap(second).transcript;
    require(std::count_if(said.begin(), said.end(), [](const auto& e) { return e.text.find("for the loaded one") != std::string::npos; }) == 1, "once");
    require(r.prompts.back().find("notes.txt") != std::string::npos && r.prompts.back().find("old words") == std::string::npos, "with its file, and without what stood in its prompt");
    const std::string both = "old words\nstill typed";
    require(r.draft(second).text == both && r.draft(first).text == "kept here", "each prompt has its own words, in sight");
    require(r.snap(first).transcript.empty() && r.snap(first).queue.empty(), "nothing reached the old one");

    r.reopen();
    require(r.draft(second).text == both && r.draft(first).text == "kept here", "and after a quit");

    // With nothing entered on its page it has its own words again.
    r.act(sync::kCmdSessionClose, second);
    require(r.desktop->pump_until([&] { return r.shown() == first && archived() == 1; }), "archived");
    require(r.desktop->window().load_session(second).is_ok(), "picked");
    require(r.desktop->window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
    require(r.desktop->pump_until([&] { return r.shown() == second; }) && r.draft(second).text == both, "as they were");

    // Closed on its page: back at the press, and archived again when it comes.
    r.act(sync::kCmdSessionClose, second);
    require(r.desktop->pump_until([&] { return r.shown() == first && archived() == 1; }), "archived again");
    require(r.desktop->window().load_session(second).is_ok(), "picked again");
    r.press('w', kCommand);
    require(r.shown() == first && !r.desktop->shell().archive_question_open(), "its page is gone");
    require(r.desktop->pump_until([&] {
                return r.desktop->window_sync()->pending_command_count() == 0 && !r.is_open(second) && archived() == 1 && r.snap(second).closed;
            }), "and it is archived");

    // A new session asked for on its page: the load's page is left, and one is made.
    require(r.desktop->window().load_session(second).is_ok(), "and again");
    r.press('n', kCommand);
    require(r.desktop->pump_until([&] { return r.shows_the_newest_of(3); }), "the new one is shown, the loaded one open behind it");
    require(r.is_open(second) && r.shown() != second, "each is its own");

    // One that is refused: what was entered is the person's again, unsent, and the window says so.
    require(r.desktop->shell().select_session(r.desktop->tab("alpha").tab_id, first, 0).is_ok(), "the first");
    r.desktop->pump();
    const auto given = r.prompts.size();
    require(r.desktop->window().load_session(second + 1000).is_ok(), "one the server does not have");
    r.send("for nobody");
    require(r.desktop->pump_until([&] { return r.shown() == first; }), "the page is gone");
    r.desktop->pump();
    require(r.draft(first).text == "kept here" && r.draft(first).held_text == "for nobody", "its words are held");
    require(r.desktop->shell().problem_lines().of(first).find("The session was not loaded") != std::string::npos, "and it is said");
    require(r.prompts.size() == given, "nothing is sent");
}

// The window is started again before the load has gone: what was put on the page is with the session once it opens.
void restarted_while_it_loads(const char* root) {
    Rig r(root);
    const auto first = r.shown();
    const auto second = r.another();
    r.act(sync::kCmdSessionClose, second);
    require(r.desktop->pump_until([&] { return r.shown() == first && !r.is_open(second); }), "archived");
    r.answer = true;
    r.desktop->link().set_outage(true);
    require(r.desktop->window().load_session(second).is_ok(), "picked");
    window::QuotedImageRef notes;
    notes.path = "notes.txt";
    notes.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(5, std::uint8_t{'n'});
    r.desktop->shell().draft_for_session(r.shown()).quoted_images = {notes};
    r.type("look at this");
    std::vector<std::uint8_t> bytes;
    require(r.desktop->window().save_handover(bytes).ok(), "it is handed over");
    r.desktop.reset();
    require(!r.server->drivers().session(std::to_string(first))->closed && r.snap(second).closed, "the server has heard nothing");
    r.desktop = std::make_unique<Desktop>(*r.server, r.config, &bytes);
    require(r.desktop->pump_until([&] { return r.is_open(second); }), "it opens");
    r.desktop->pump();
    require(r.draft(second).text == "look at this" && r.draft(second).quoted_images.size() == 1, "with what was put there");
    require(r.draft(first).text.empty() && r.draft(first).quoted_images.empty(), "and none of it in the other");
    require(r.desktop->shell().select_session(r.desktop->tab("alpha").tab_id, second, 0).is_ok(), "shown");
    r.press(kEnter);
    r.press(kEnter);
    const auto given = [&] {
        return std::count_if(r.prompts.begin(), r.prompts.end(), [](const auto& line) { return line.find("notes.txt") != std::string::npos; });
    };
    require(r.desktop->pump_until([&] { return given() == 1; }, 400), "it goes");
    r.desktop->pump(20);
    require(given() == 1 && r.draft(second).quoted_images.empty(), "once");
}

// An archived session that an import brought has no directory yet, and a new one is made while the server runs: each works
// where ais.json says from its first turn, and so do its files; a cold open changes nothing.
// So it is too while another AI's entry is set aside for a mistake in it.
void where_it_works(const char* root, bool another_aside) {
    Rig r(root);
    const auto first = r.shown();
    const auto second = r.another();
    r.act(sync::kCmdSessionClose, second);
    const auto here = fs::canonical(r.state.path) / "beans";
    fs::create_directories(here);
    r.config.machine_name = "here";
    edit(r.state.path / "nexus-config" / "ais.json", R"("accounts":["fixture","home","code"],)",
         R"("accounts":["fixture","home","code"],"instances":[{"name":"main","machine":"here","dir":")" + here.string() + R"("}],)");
    if (another_aside) {
        edit(r.state.path / "nexus-config" / "ais.json", R"("accounts":["fixture","paid"]})",
             R"("accounts":["fixture","paid"]},{"name":"a.b","accounts":["fixture"]})");
        fs::remove(r.state.path / "nexus-config" / "roster.last");      // or that is what is read
    }
    r.reopen();
    const auto& all = r.desktop->shell().tab_strip().tabs();
    require(std::none_of(all.begin(), all.end(), [](const auto& tab) { return tab.title == "a.b"; }), "the bad entry has no tab");
    require(r.snap(first).config.project_dir == here, "the open one works there");
    auto brought = r.snap(second).config;
    brought.project_dir.clear();
    brought.binary.clear();
    require(r.server->drivers().create_or_update_session(brought).is_ok(), "as an import leaves it");
    require(r.desktop->window().load_session(second).is_ok(), "picked");
    window::QuotedImageRef notes;
    notes.path = "notes.txt";
    notes.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(5, std::uint8_t{'n'});
    r.desktop->shell().draft_for_session(r.shown()).quoted_images = {notes};
    r.answer = true;
    const auto spawned = r.host.spawned_specs().size();
    const auto prompts = r.prompts.size();
    r.send("look at this");
    require(r.desktop->pump_until([&] { return r.prompts.size() == prompts + 1; }, 400), "it goes");
    require(r.shown() == second && r.snap(second).config.project_dir == here && !r.snap(second).config.binary.empty(), "loaded, it works there too");
    require(r.host.spawned_specs().size() == spawned + 1 && r.host.spawned_specs().back().cwd == here, "and so does its driver");
    const auto files = [&] {
        return std::count_if(fs::recursive_directory_iterator(here), fs::recursive_directory_iterator(), [](const auto& e) { return e.path().filename() == "notes.txt"; });
    };
    require(files() == 1, "its file is there");
    const auto third = r.another();
    require(r.snap(third).config.project_dir == here, "a new one like it is there as well");
    r.reopen();
    require(r.snap(second).config.project_dir == here && r.snap(third).config.project_dir == here && files() == 1, "and after a cold open");
}

// On that page too a message takes the files that are ready; one that still loads stays, and goes with the prompt to the
// session once it is made.
void a_file_on_its_page(const char* root) {
    Rig r(root);
    r.press('n', kCommand);
    const auto page = r.shown();
    window::QuotedImageRef loads, notes;
    loads.path = "loads.txt";
    loads.file_state = window::QuotedFileState::Loading;
    loads.file_load = 9;
    notes.path = "notes.txt";
    notes.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(5, std::uint8_t{'n'});
    r.desktop->shell().draft_for_session(page).quoted_images = {loads, notes};
    r.send("with a file");
    const auto waits = [&](std::uint64_t sid) {
        const auto& d = r.draft(sid);
        return d.text.empty() && d.held_text.empty() && d.quoted_images.size() == 1 && d.quoted_images[0].path == "loads.txt";
    };
    require(waits(page), "the message has left the page, and what loads is there");
    require(r.desktop->pump_until([&] { return r.shows_the_newest_of(2); }), "it is made");
    require(r.shown() != page && waits(r.shown()), "what loads is above its prompt, and the message is on its way");
}

// The files above the prompt of a session that is closed go with it (v1.0.80 src/frame_host.cpp dropTabsNotIn): nobody sees
// them, and an update would wait for them for ever. What is above another prompt stays.
void files_of_a_closed_session(const char* root) {
    Rig r(root);
    const auto first = r.shown();
    r.press('n', kCommand);
    require(r.desktop->pump_until([&] { return r.shows_the_newest_of(2); }), "a second session");
    const auto made = r.shown();
    const auto attach = [&](std::uint64_t sid, std::size_t bytes) {
        window::QuotedImageRef file;
        file.path = "notes.bin";
        file.file_bytes = std::make_shared<const std::vector<std::uint8_t>>(bytes, std::uint8_t{'n'});
        r.desktop->shell().draft_for_session(sid).quoted_images.push_back(std::move(file));
    };
    attach(first, 5);
    attach(made, std::size_t(9) << 20);
    r.desktop->pump();
    require(r.desktop->window().holds_an_update() && r.draft(made).quoted_images.size() == 1, "an update waits for it");
    r.type("/close");
    r.press(kEnter);
    require(r.desktop->pump_until([&] { return !r.is_open(made); }), "the session is closed");
    r.desktop->pump();
    require(!r.desktop->window().holds_an_update(), "and an update waits no more");
    require(r.draft(first).quoted_images.size() == 1, "the other session's file is where it was");
}

// A conversation longer than one message may be is no hindrance to a new window: the server gives it again.
void a_long_one_is_handed_over(const char* root) {
    Rig r(root);
    const auto sid = r.shown();
    for (int i = 0; i < 40; ++i)
        require(r.server->drivers().append_answer(std::to_string(sid), std::to_string(i) + std::string(500'000, 'x')).is_ok(), "a long answer");
    auto& own = r.desktop->shell().transcript_for_session(sid);
    require(r.desktop->pump_until([&] { return own.committed_entries().size() == 40; }, 400), "20 MB are in the window");
    own.scroll_to(120.0f, 100'000.0f);
    std::vector<std::uint8_t> bytes;
    const auto kept = r.desktop->window().save_handover(bytes);
    require(kept.ok(), "it is handed over");
    require(bytes.size() < 1u << 20, "without the conversation");
    window::WindowShell next;
    // The shell's own part comes after a word and its length (UnifiedWindowEngine::save_handover).
    store::Reader read(bytes);
    (void)read.u32();
    const auto shell = read.bytes();
    require(next.restore_handover(store::ByteSpan(shell.data(), shell.size())).is_ok(), "the next window takes it");
    require(next.transcript_for_session(sid).scroll_y() == 120.0f && next.transcript_for_session(sid).committed_entries().empty(),
            "and stands where the person stood");
    // Its first look at the server's words brings the conversation back, and nothing new in it.
    for (int i = 0; i < 3; ++i) next.sync_from_engine(*r.desktop->window_sync(), sync::LinkPhase::Connected, 0, 0.0, {});
    require(next.transcript_for_session(sid).committed_entries().size() == 40, "the conversation is there again");
    require(!next.transcript_for_session(sid).has_unread_tail() && next.transcript_for_session(sid).scroll_y() == 120.0f, "nothing of it is unread");
}

// /new, with a name after it, and /close, which asks nothing; on the AI's last session it is /clear, and /close confirm is not.
void typed_new_and_close(const char* root) {
    Rig r(root);
    const auto first = r.shown();
    r.type("/new release notes");
    r.press(kEnter);
    require(r.shown() != first && r.draft(first).text.empty(), "its page is in view, and the command has left the prompt");
    require(r.desktop->pump_until([&] { return r.shows_the_newest_of(2); }), "it is made");
    r.desktop->pump();
    const auto made = r.shown();
    require(sync::read_replicated_session_name(*r.desktop->window_sync(), made) == "release notes", "with its name");
    r.send("some work");
    r.desktop->pump();
    r.type("/close");
    r.press(kEnter);
    require(!r.desktop->shell().archive_question_open(), "nothing is asked, though there is work in it");
    require(r.desktop->pump_until([&] { return !r.is_open(made); }), "it is archived");
    require(r.shown() == first, "the other is in view");
    r.answer = true;
    r.send("words");
    require(r.desktop->pump_until([&] { return r.snap(first).transcript.size() >= 2; }), "it works");
    r.type("/close");
    r.press(kEnter);
    require(r.desktop->pump_until([&] { return r.snap(first).transcript.empty(); }), "the last one is cleared");
    require(r.is_open(first) && r.open_sessions().size() == 1, "and stays");
    // Command-W on it does the same, once it is asked.
    r.send("more words");
    require(r.desktop->pump_until([&] { return r.snap(first).transcript.size() >= 2; }), "it works again");
    r.desktop->pump();
    r.press('w', kCommand);
    require(r.desktop->shell().archive_question_open(), "it is asked");
    r.press(kEnter);
    require(r.desktop->pump_until([&] { return r.snap(first).transcript.empty(); }), "the only one is cleared");
    require(r.is_open(first) && r.open_sessions().size() == 1, "and stays, too");
    // /close confirm closes it, and a fresh one is in view.
    r.type("/close confirm");
    r.press(kEnter);
    require(r.desktop->pump_until([&] { return !r.is_open(first) && r.shown() != first && r.shown() != 0; }), "the only one is closed");
    require(r.open_sessions().size() == 1 && r.draft(r.shown()).text.empty(), "for a fresh one");
}

// Command-N: a session like the one in view, not like the AI's first, shown in its tab, its AI sent the opening the game
// has for it, which nothing shows; asked for once though its answer was lost.
void a_new_session(const char* root) {
    Rig r(root);
    (void)r.shown();
    const auto second = r.another();
    r.act(sync::kCmdSessionSetModel, second, "opus");
    r.act(sync::kCmdSessionSetAccount, second, "home");
    r.press('n', kCommand);
    r.press('n', kCommand);     // pressed again while it is on its way: the one on its way is the one they get
    require(r.desktop->window().tick_window_sync().is_ok(), "it is asked for");
    r.server->pump_sync();
    r.desktop->link().drop_channel_queues(sync::kChannelCmd);
    r.desktop->window_sync()->on_link_reconnected();
    require(r.desktop->pump_until([&] { return r.shows_the_newest_of(3); }), "the tab shows a new session");
    r.desktop->pump();
    const auto made = r.shown();
    require(r.open_sessions().size() == 3, "one was made");
    require(r.snap(made).config.model == "opus" && r.snap(made).config.account == "home", "like the one that was in view");
    require(r.prompts.size() == 1 && r.prompts[0].find("Let's begin") != std::string::npos, "its AI has the opening");
    require(r.snap(made).transcript.empty() && r.snap(made).open_turn != 0, "which no conversation shows");
    // Its AI's answer to the opening is no work of the person's: it closes with nothing asked.
    r.host.enqueue_stdout("alpha", kResult);
    r.desktop->pump();
    r.press('w', kCommand);
    require(!r.desktop->shell().archive_question_open(), "nothing asked");
    require(r.desktop->pump_until([&] { return !r.is_open(made); }), "and it is archived");

    // /new <name>, and an opening the person has turned off, while nexus runs.
    edit(r.game / "scripts/views/theme.star", "\"session_new_prompt\": \"Let's begin\"", "\"session_new_prompt\": \"\"");
    edit(r.game / "scripts/views/session_labels.star", "if opening_prompt() != \"Let's begin\" or opening_prompt({\"theme_mode\": \"none\"}) != \"Let's begin\":",
         "if opening_prompt() != \"\":");
    bool changed = false;
    require(r.server->reload_starlark_if_changed(&changed).ok && changed, "the edited script is taken by the server");
    require(r.desktop->window().reload_starlark_if_changed(&changed).ok, "and by the window");
    const auto before = r.shown();
    require(r.desktop->window().new_session("  release notes ").is_ok(), "ask for a named one");
    require(r.desktop->window().flush_composer_checkpoint_for_test().ok(), "composer checkpoint written");
    require(r.desktop->pump_until([&] { return r.shown() != before && r.server->drivers().session(std::to_string(r.shown())) != nullptr; }), "it is shown");
    r.desktop->pump();
    require(sync::read_replicated_session_name(*r.desktop->window_sync(), r.shown()) == "release notes", "with its name");
    require(r.prompts.size() == 1, "and nothing was sent");
}

// /goal, typed: to Claude as its own command, shown to the window once Claude holds it, answered, cleared by a stop.
void a_goal(const char* root) {
    Rig r(root);
    const auto sid = r.shown();
    const auto goal = [&] {
        const auto held = sync::read_replicated_session_goal(*r.desktop->window_sync(), sid);
        return held ? held->goal : std::string();
    };
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "/goal");
    require(r.desktop->pump_until([&] { return r.last_entry(sid).rfind("No active goal.", 0) == 0; }), "none is said");
    require(r.prompts.empty(), "and nothing goes to the AI");
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "/goal win the match");
    require(r.desktop->pump_until([&] { return r.prompts.size() == 1; }), "the command goes");
    require(r.prompts[0].find(R"("content":"/goal win the match")") != std::string::npos, "alone");
    require(goal().empty(), "no goal is shown that the AI has not said it has");
    r.host.enqueue_stdout("alpha", R"({"type":"system","subtype":"local_command_output","content":"Goal set: win the match"})");
    require(r.desktop->pump_until([&] { return goal() == "win the match"; }), "shown once it holds it");
    r.host.enqueue_stdout("alpha", kResult);
    r.desktop->pump();
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "/goal");
    require(r.desktop->pump_until([&] { return r.last_entry(sid) == "**Active goal**\n\nwin the match"; }), "and answered");
    r.act(sync::kCmdSessionStop, sid);
    require(goal().empty(), "the person's stop ends it");
    r.desktop->type_and_submit(r.desktop->tab("alpha"), "next");
    require(r.desktop->pump_until([&] { return r.prompts.size() == 2; }), "the person prompts");
    require(r.prompts[1].find(R"("content":"/goal clear")") != std::string::npos, "it is cleared in Claude first");
    r.host.enqueue_stdout("alpha", kResult);
    require(r.desktop->pump_until([&] { return r.prompts.size() == 3; }), "then the prompt goes");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        // Two halves, each in a time limit of its own (app/CMakeLists.txt): the page of a session on its way, and the rest.
        const bool page = argc == 3 && std::string_view(argv[2]) == "page";
        require(argc == 2 || page, "expected the Nexus source root");
        if (page) {
            pressed_before_it_is_made(argv[1]);
            stopped_before_it_is_made(argv[1]);
            closed_before_it_is_made(argv[1]);
            closed_before_it_is_made(argv[1], true);
            closed_before_it_is_made(argv[1], true, true);
            commands_that_wait_on_its_page(argv[1]);
            stopped_twice_before_it_is_made(argv[1], false);
            stopped_twice_before_it_is_made(argv[1], true);
            a_buying_command_goes_alone(argv[1]);
            a_stop_gives_back_what_waits(argv[1], true);
            a_stop_gives_back_what_waits(argv[1], false);
            a_stop_there_waits_for_no_file(argv[1], "/stop");
            a_stop_there_waits_for_no_file(argv[1], "/stop all");
            pressed_while_it_loads(argv[1]);
            restarted_while_it_loads(argv[1]);
            a_file_on_its_page(argv[1]);
            std::cout << "desktop session life, its page: every phase passed\n";
            return 0;
        }
        closed_and_loaded(argv[1]);
        closed_from_elsewhere(argv[1]);
        closed_while_waiting(argv[1]);
        entered_behind_a_close(argv[1]);
        the_last_one(argv[1]);
        another_account(argv[1]);
        a_goal(argv[1]);
        a_new_session(argv[1]);
        an_account_billed_by_use(argv[1]);
        where_it_works(argv[1], false);
        where_it_works(argv[1], true);
        files_of_a_closed_session(argv[1]);
        typed_new_and_close(argv[1]);
        a_long_one_is_handed_over(argv[1]);
        std::cout << "desktop session life: every phase passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
