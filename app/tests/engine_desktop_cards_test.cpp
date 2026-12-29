// The window's cards answered from the keyboard, the whole way (swap rows 4.8, 4.13, 4.14): the real engines, the game's
// own scripts and the real Prax window, by the inputs core sends. A secret is typed, sent and cancelled; the archive
// question is answered both ways; help is closed; a frame Prax does not draw shows the card by hand at once; and a window
// left alone locks by itself, its question gone.

#include "desktop_test_harness.h"

#include "app/engine/secret_service.h"
#include "app/engine/ui_layer_store.h"
#include "app/engine/window_actions.h"
#include "app/engine/window_host.h"
#include "app/engine/window_secrets.h"
#include "app/sync/wire.h"
#include "app/window_prax/prax_painter.h"
#include "core/window/window.h"

#include <chrono>
#include <cstdio>
#include <exception>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using test::Desktop;
using test::require;
namespace ci = nexus::core::interface;

constexpr const char* kValue = "fakeQm8vTrXwPq5LnZk3HdYs7Jb2";
constexpr std::uint32_t kEnter = 13, kEscape = 27;

// The window's clock, for paint and input alike: held, and moved on by the test.
double g_now = 10.0;

// The Prax window, whose frames can be made to fail.
struct Failing final : engine::WindowPainter {
    std::shared_ptr<engine::WindowPainter> to = window_prax::make_prax_painter();
    bool fails = false;
    bool show(const std::string& theme, const std::string& view, std::string& error) override { return to->show(theme, view, error); }
    bool paint(const engine::WindowPaint& f, Events& events, std::string& error) override {
        if (!fails) return to->paint(f, events, error);
        error = "made to fail";
        return false;
    }
    bool input(const ci::Input& e, double t, Events& events) override { return to->input(e, t, events); }
    bool focused_input(const ci::Input& e, double t, Events& events) override { return to->focused_input(e, t, events); }
    bool holds_press() const override { return to->holds_press(); }
    void cancel(double t, bool covered, bool blur) override { to->cancel(t, covered, blur); }
    void forget() override { to->forget(); }
    engine::WindowOutput output() const override { return to->output(); }
    bool wants_frame(double t) const override { return to->wants_frame(t); }
};

void run(const std::string& repo_root) {
    test::Scratch state("nexus-cards");
    (void)test::write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"default":"fixture","admin":true}]})");
    test::PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d7";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.frame_time_override = [](std::uint64_t) {
        return engine::AnimationClock::Clock::time_point{} +
               std::chrono::duration_cast<engine::AnimationClock::Clock::duration>(std::chrono::duration<double>(g_now));
    };
    const auto painter = std::make_shared<Failing>();
    config.window_painter = painter;
    engine::UnifiedServerEngine server(config);
    const auto opened = server.open();
    if (!opened.ok()) throw std::runtime_error("server: " + opened.what);
    Desktop desktop(server, config);
    desktop.open_board();
    const auto alpha = desktop.tab("alpha");
    desktop.select(alpha);
    auto& window = desktop.window();
    auto& shell = desktop.shell();

    const auto key = [&](std::uint32_t sym) {
        ci::Input in;
        in.kind = ci::InputKind::key_down;
        in.key_sym = sym;
        window.route_input(in);
    };
    // A character as core sends it: its key, then its text.
    const auto type = [&](const std::string& text) {
        for (const char c : text) {
            key(static_cast<std::uint32_t>(c));
            ci::Input in;
            in.kind = ci::InputKind::text;
            in.text = std::string(1, c);
            window.route_input(in);
        }
    };
    const auto paste = [&](const std::string& text) {
        ci::Input in;
        in.kind = ci::InputKind::text;
        in.text = text;
        window.route_input(in);
    };
    std::uint64_t frame = 100000;
    const auto draw = [&] {
        std::vector<std::uint8_t> rgba;
        require(window.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", ++frame, 640, 360,
                                           rgba, 1.0f, nullptr, true).ok(), "a frame");
        return rgba;
    };

    // A secret.
    std::vector<std::string> answers;
    const auto answered = [&](const signin::SecretReply& r) { answers.push_back(r.stored ? "stored" : r.reason); };
    const auto ask = [&] {
        require(server.secrets()->ask(alpha.session_id, "fixture", "oauth-token", "to sign in", answered).empty(), "alpha asks");
        desktop.pump();
        require(shell.secret_dialog().is_open() && shell.painter_cards(), "the game's card is open");
    };
    ask();
    const auto told = window.window_host()->event_calls();
    type(kValue);
    require(shell.secret_dialog().card().pill.secret_bytes == kValue, "typed into the Prax field, all of it");
    require(window.window_host()->event_calls() == told, "and no script was told a key of it");
    paste("first\nsecond");
    desktop.pump();
    require(shell.secret_dialog().card().pill.secret_bytes == kValue, "two lines are refused whole");
    require(window.window_host()->output().secret, "the platform is told a secret is typed");
    key(kEnter);
    desktop.pump();
    require(!shell.secret_dialog().is_open() && answers == std::vector<std::string>{"stored"}, "Return sends it");
    ask();
    key(kEscape);
    desktop.pump();
    require(!shell.secret_dialog().is_open() && answers.back() == "cancelled", "Escape cancels it");

    // The archive question.
    unsigned archived = 0;
    shell.set_session_archive_handlers(
        [&](std::uint64_t, std::uint64_t) -> std::optional<window::SessionArchiveTarget> {
            return window::SessionArchiveTarget{alpha.session_id, "tidy up", true};
        },
        [&](std::uint64_t, std::uint64_t) {
            ++archived;
            return true;
        });
    const auto question = [&] {
        window::KeyEvent close{window::KeyCode::CharW};
        close.super_or_cmd = true;
        (void)shell.key_press(close, g_now);
        require(shell.archive_question_open(), "the question is open");
        desktop.pump();
    };
    question();
    key('x');
    require(shell.archive_question_open(), "another key does nothing");
    key(kEscape);
    require(!shell.archive_question_open() && archived == 0, "Escape is no");
    question();
    key(kEnter);
    require(!shell.archive_question_open() && archived == 1, "Return is yes");
    desktop.pump();

    // Help.
    (void)engine::run_window_actions({shell, g_now, window.window_sync(), &window}, R"([{"do":"show_help"}])");
    desktop.pump();
    require(shell.help_open(), "help is open");
    key(kEnter);
    key('x');
    require(shell.help_open(), "only Escape closes it");
    key(kEscape);
    require(!shell.help_open(), "and it does");
    desktop.pump();
    require(shell.draft_for_session(alpha.session_id).text.empty(), "nothing typed at a card reached the prompt");

    // The vault's own pages, typed as commands.
    const auto say = [&](const std::string& command) {
        g_now += 1.5;     // what is typed as a secret's card goes by itself is dropped for a second
        shell.draft_for_session(alpha.session_id).text.clear();
        type(command);
        key(kEnter);
        desktop.pump();
        require(shell.draft_for_session(alpha.session_id).text.empty(), "the command leaves the prompt");
    };
    using Page = engine::WindowSecrets::VaultPage;
    auto& secrets = *window.secrets();
    const auto page = [&] { return secrets.vault().page; };
    say("/secrets");
    require(page() == Page::Names && secrets.vault().names.empty() && secrets.vault().why == "vault_empty" && shell.vault_card_open(),
            "none stored yet, and no login of the account's among them");
    key(kEscape);
    desktop.pump();
    require(page() == Page::None && !shell.vault_card_open(), "Escape closes it");
    say("/secrets set EXAMPLE_API_KEY");
    require(page() == Page::Write && shell.secret_dialog().is_open(), "a value is asked for");
    paste(std::string("  ") + kValue + " ");
    key(kEnter);
    require(page() == Page::Saving && shell.secret_dialog().is_open(), "on its way, the card stays");
    paste("typed-too-late");
    key(8);
    require(shell.secret_dialog().card().pill.secret_bytes == std::string("  ") + kValue + " ", "and takes nothing more");
    desktop.pump();
    require(page() == Page::None && !shell.secret_dialog().is_open(), "saved, it goes");
    say("/secrets set OTHER");
    type("x");
    key(kEnter);
    desktop.pump();
    say("/secrets set ACCT_FIXTURE_OAUTH_TOKEN");
    type("fake-other");
    key(kEnter);
    desktop.pump();
    require(page() == Page::Write && secrets.vault().why == "vault_save_failed" &&
                shell.secret_dialog().card().pill.secret_bytes == "fake-other", "a login's place is refused, and what was typed is kept");
    key(kEscape);
    desktop.pump();
    require(page() == Page::None && !shell.secret_dialog().is_open(), "and Escape gives up");
    for (const char* login : {"ACCT_FIXTURE_OAUTH_TOKEN", "acct_fixture_oauth_token"}) {
        say(std::string("/secrets ") + login);
        require(page() == Page::Message && secrets.vault().why == "vault_failed" && secrets.vault_value().empty(), "a login is never shown");
        key(kEscape);
        // At once, before the window's next beat: the page put away is not the one opened.
        say("/secrets");
        require(page() == Page::Names && shell.vault_card_open(), "opened again on the press");
        key(kEscape);
        desktop.pump();
    }
    // An entry holds 64 KiB, an account's secret 16.
    say("/secrets set LONG");
    paste(std::string(40000, 'q'));
    require(shell.secret_dialog().card().pill.secret_bytes.size() == 40000, "a long entry");
    paste(std::string(30000, 'q'));
    desktop.pump();
    require(shell.secret_dialog().card().pill.secret_bytes.size() == 40000, "and no longer than 64 KiB");
    key(kEnter);
    desktop.pump();
    require(page() == Page::None, "saved whole");
    // A layer whose words are none: nexus's own are said, and the card is there.
    {
        std::string error;
        require(engine::ui_layer_store::save(server.store(), R"({"settings":{"ui_text":{"vault_enter_value":5}}})", "[]", error), error.c_str());
        desktop.pump();
        say("/secrets set WORDS");
        require(page() == Page::Write && shell.secret_dialog().is_open(), "a page is never open unseen");
        key(kEscape);
        desktop.pump();
        require(engine::ui_layer_store::save(server.store(), R"({"settings":{}})", "[]", error), error.c_str());
        desktop.pump();
    }
    // Only spaces: v1 askCard does not submit (askValue is empty). A key is the same. Several lines are sent as
    // typed, and the vault refuses them and keeps the write page (vaultSecretShape).
    say("/secrets set OTHER");
    paste("   ");
    key(kEnter);
    require(page() == Page::Write && secrets.vault().why == "vault_enter_value" &&
                shell.secret_dialog().card().pill.secret_bytes == "   ",
            "spaces are not sent");
    key(kEscape);
    desktop.pump();
    say("/secrets set EXAMPLE_API_KEY");
    paste(" 	 ");
    key(kEnter);
    require(page() == Page::Write && secrets.vault().why == "vault_enter_value", "a key of only spaces is not sent");
    key(kEscape);
    desktop.pump();
    // Locked, or its link lost, with a value shown: each wipes it.
    say("/secrets EXAMPLE_API_KEY");
    require(page() == Page::Read, "shown");
    shell.client_lock() = window::ClientLock(60.0, true);
    (void)draw();
    require(page() == Page::None && secrets.vault_value().empty(), "the lock closes it");
    shell.client_lock() = window::ClientLock(600.0, false);
    desktop.pump();
    say("/secrets EXAMPLE_API_KEY");
    secrets.link_lost();
    (void)draw();
    require(page() == Page::None && secrets.vault_value().empty(), "and so does a lost link");
    desktop.pump(20);
    say("/secrets");
    require(secrets.vault().names == std::vector<std::string>{"EXAMPLE_API_KEY", "LONG", "OTHER"} && secrets.vault().lit == "EXAMPLE_API_KEY", "the names alone");
    key(0xFF52u);
    require(secrets.vault().lit == "OTHER", "Up from the first is the last");
    key(0xFF54u);
    require(secrets.vault().lit == "EXAMPLE_API_KEY", "and round");
    // An ask of the AI's waits under the person's own page.
    require(server.secrets()->ask(alpha.session_id, "fixture", "oauth-token", "to sign in", answered).empty(), "alpha asks meanwhile");
    desktop.pump();
    require(shell.vault_card_open() && !shell.secret_dialog().is_open(), "the page stays");
    key(kEnter);
    desktop.pump();
    require(page() == Page::Read && secrets.vault_value() == kValue, "Return opens it, its blanks gone as a key's do");
    require(secrets.facts_json().find(kValue) == std::string::npos, "no fact holds it");
    // Its pill shows it only while a press holds it.
    const auto masked = draw();
    const auto at = [&](ci::InputKind kind, float y) {
        ci::Input in;
        in.kind = kind;
        in.x = 320.0f;
        in.y = y;
        window.route_input(in);
    };
    bool seen = false;
    for (float y = 184.0f; y < 260.0f && !seen && page() == Page::Read; y += 6.0f) {
        at(ci::InputKind::pointer_down, y);
        (void)draw();
        seen = draw() != masked;
        at(ci::InputKind::pointer_up, y);
        (void)draw();
    }
    require(seen && page() == Page::Read && draw() == masked, "a press shows it, and its lift masks it again");
    // Another tab in front, and all of it goes.
    require(shell.select_tab(1, g_now).is_ok(), "the dashboard");
    desktop.pump();
    require(page() == Page::None && secrets.vault_value().empty() && !shell.vault_card_open(), "closed and wiped");
    require(shell.select_tab(alpha.tab_id, g_now).is_ok(), "alpha again");
    desktop.pump();
    require(shell.secret_dialog().is_open(), "and the ask that waited is shown");
    key(kEscape);
    desktop.pump();

    // Prax draws nothing: the same frame has the card, drawn by hand, and its keys are answered there.
    painter->fails = true;
    const auto bare = draw();
    painter->fails = false;
    ask();
    painter->fails = true;
    const auto shown = draw();
    require(!shell.painter_cards() && shown != bare, "the first frame that fails shows the card by hand");
    key(kEscape);
    desktop.pump();
    require(!shell.secret_dialog().is_open() && answers.back() == "cancelled", "and it is answered");
    painter->fails = false;
    desktop.pump();

    // The server is lost: what it sends is of a wire this window cannot read. A second later the card holds the tab.
    const auto text = [&](const std::string& typed) {
        ci::Input in;
        in.kind = ci::InputKind::text;
        in.text = typed;
        window.route_input(in);
    };
    text("kept");
    require(shell.draft_for_session(alpha.session_id).text == "kept", "a draft before the loss");
    sync::SyncVersion newer;
    newer.wire_major = 99;
    newer.min_reader_major = 99;
    // A stop on a key of the person's own, set after the window last read its keys.
    std::string error;
    require(engine::ui_layer_store::save(server.store(), R"({"version":1,"settings":{"window_keys":{"Command+K":"stop","Command+1":"tab_1"}}})",
                                         "[]", error), error.c_str());
    desktop.pump();
    const auto caret = [&] {
        std::vector<std::uint8_t> rgba;
        nexus::core::window::TextCaret at{};
        require(window.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", ++frame, 640, 360,
                                           rgba, 1.0f, &at, true).ok(), "a frame");
        return at.width != 0;
    };
    require(caret(), "the prompt has its caret");
    const auto before_loss = draw();
    const auto alien = sync::wire::encode_frame(newer, sync::wire::MsgType::DeltaBatch, {});
    desktop.link().inject_server_to_window(sync::kChannelState, store::ByteSpan(alien));
    // The middle of the window, where the card is and nothing else moves.
    const auto middle = [](const std::vector<std::uint8_t>& rgba) {
        std::vector<std::uint8_t> out;
        for (std::size_t y = 160; y < 200; ++y) out.insert(out.end(), rgba.begin() + (y * 640 + 200) * 4, rgba.begin() + (y * 640 + 440) * 4);
        return out;
    };
    require(shell.set_tab_sessions(alpha.tab_id, {alpha.session_id, alpha.session_id + 1000}).is_ok() &&
                shell.open_tab_menu(alpha.tab_id, window::TabMenuKind::SessionMenu).is_ok(), "its session menu is open");
    (void)draw();
    require(shell.disconnected_holds() && !shell.link_refusal().empty(), "a refusal's card shows at once");
    require(shell.active_tab_menu() == window::TabMenuKind::None, "and the menu is gone");
    const auto calm = draw();
    require(middle(calm) != middle(before_loss), "the card is drawn");
    g_now += 0.7;
    require(middle(draw()) == middle(calm), "and still: a later frame is the same");
    const auto sent = window.window_sync()->command_checkpoint_range().last_sequence;
    text("lost");
    key(kEnter);
    key('x');
    require(shell.open_tab_menu(alpha.tab_id, window::TabMenuKind::SessionMenu).code() != store::Status::Code::Ok, "no menu opens");
    require(shell.draft_for_session(alpha.session_id).text == "kept", "the prompt keeps its text and takes none");
    require(window.window_sync()->command_checkpoint_range().last_sequence == sent, "and nothing was queued to send");
    require(!window.window_host()->output().has_caret && !caret(), "no caret");
    const auto command = [&](std::uint32_t sym) {
        ci::Input in;
        in.kind = ci::InputKind::key_down;
        in.key_sym = sym;
#if defined(__APPLE__)
        in.modifiers = ci::mod::super;
#else
        in.modifiers = ci::mod::alt;
#endif
        window.route_input(in);
    };
    command('k');
    require(window.window_sync()->command_checkpoint_range().last_sequence == sent + 1, "a stop always goes");
    command('1');
    require(shell.tab_strip().active_tab_id() != alpha.tab_id && shell.disconnected_holds(), "a tab key goes on, to a tab as held");
    require(shell.select_tab(alpha.tab_id, g_now).is_ok(), "back");
    window.window_sync()->on_link_reconnected();
    require(desktop.pump_until([&] { return !shell.disconnected_holds(); }), "heard again, the card goes");
    require(caret(), "and the caret is back");
    text("!");
    require(shell.draft_for_session(alpha.session_id).text == "kept!", "and typing goes on where it was");
    shell.draft_for_session(alpha.session_id).text.clear();

    // A server that stops without a word: frames drawn, half a second apart, and it takes no turn.
    const auto silence = [&](int halves) {
        for (int i = 0; i < halves; ++i) {
            g_now += 0.5;
            (void)draw();
        }
    };
    desktop.pump();
    for (int i = 0; i < 20; ++i) {
        g_now += 0.5;
        desktop.pump(1);
    }
    require(!shell.disconnected_holds(), "a server that runs is not lost for having nothing to say");
    desktop.pump();
    silence(8);     // the question is on its way
    g_now += 3600.0;
    (void)draw();
    require(!shell.disconnected_holds(), "nor for the hour in which the window drew nothing");
    desktop.pump();
    silence(13);    // lost at the twelfth
    require(!shell.disconnected_holds(), "the card waits its second");
    silence(1);
    require(shell.disconnected_holds() && shell.link_refusal().empty(), "then it stands, with no refusal to tell");
    desktop.pump();
    require(!shell.disconnected_holds(), "the server goes on, and its answer takes the card away");

    // Left alone, the window locks by itself, with no input, and an open question goes.
    shell.client_lock() = window::ClientLock(60.0, true);
    require(shell.client_lock().answer(shell.client_lock().prompt(), window::LockAnswer::Granted, g_now), "unlocked for a minute");
    question();
    g_now += 30.0;
    (void)draw();
    require(shell.client_lock().draws_content(), "half a minute is not idle");
    g_now += 31.0;
    (void)draw();
    require(!shell.client_lock().draws_content() && shell.client_lock().reason() == window::LockReason::Idle,
            "a minute with no input locks it");
    require(shell.client_lock().answer(shell.client_lock().prompt(), window::LockAnswer::Granted, g_now), "unlocked again");
    require(!shell.archive_question_open(), "the question does not come back");
    key(kEnter);
    require(archived == 1, "and Return archives nothing");
    server.close();
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "usage: engine_desktop_cards_test <repo root>");
        run(argv[1]);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "engine_desktop_cards_test: %s\n", e.what());
        return 1;
    }
    std::printf("engine_desktop_cards_test: all checks passed\n");
    return 0;
}
