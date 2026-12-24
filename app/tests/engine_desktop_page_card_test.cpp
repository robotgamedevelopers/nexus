// What stands over a dashboard's page has the keys, the whole way: the real engines, the game's own scripts and the real
// Prax window with a page in it (served from memory, no socket), by the inputs core sends. A secret is asked for, the
// window locks, and the server is refused, each while the page is in front: the page hears no key of it, neither its
// press, its text nor its release, then or afterwards; and the session menu does not work under the Disconnected card.
#include "desktop_test_harness.h"

#include "app/engine/secret_service.h"
#include "app/engine/window_host.h"
#include "app/sync/wire.h"
#include "app/window_prax/page/page_view.h"
#include "app/window_prax/prax_painter.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <exception>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace nexus::app;
using test::Desktop;
using test::require;
namespace ci = nexus::core::interface;

constexpr const char* kValue = "fakeQm8vTrXwPq5LnZk3";
constexpr std::uint32_t kEnter = 13, kDown = 0xFF54u;
constexpr std::uint32_t kW = 640, kH = 400;
constexpr std::uint32_t kQuiet = 0x102030, kHeard = 0xff0000;

double g_now = 10.0;   // the window's clock, for paint and input alike

// The one page there is: any key event, wherever it lands in it, turns it red for good.
struct World {
    std::string body = "<!doctype html><style>html,body{margin:0;background:#102030}</style><input id=f style='opacity:0'>"
                       "<script>document.getElementById('f').focus();"
                       "['keydown','keyup','keypress','beforeinput','input'].forEach(function(k){addEventListener(k,function(){"
                       "document.documentElement.style.background=document.body.style.background='#ff0000';},true);});</script>";
    std::atomic<double> ms{0};

    static void answer(void* context, PrFetchInterceptRequest* request) {
        const World& w = *static_cast<World*>(context);
        const PrFetchHeader type{"Content-Type", "text/html; charset=utf-8"};
        const PrFetchInterceptResponse response{.status = 200, .type = PrFetchResponseType_Basic, .headers = &type,
            .headerCount = 1, .body = PrByteView{reinterpret_cast<const std::uint8_t*>(w.body.data()), w.body.size()},
            .url = {}};
        prFetchInterceptRequestRespond(request, &response);
    }
    static double now(void* context) { return static_cast<World*>(context)->ms.load(); }
    static double wall(void* context) { return 1794326567000.0 + now(context); }
};

void run(const std::string& repo_root) {
    test::Scratch state("nexus-page-card");
    (void)test::write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"default":"fixture","admin":true}]})");
    test::write_fixture(state.path / "config", "machine studio\ndashboard id=board http://board.example.test/ Board\n");
    test::PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8d8";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.frame_time_override = [](std::uint64_t) {
        return engine::AnimationClock::Clock::time_point{} +
               std::chrono::duration_cast<engine::AnimationClock::Clock::duration>(std::chrono::duration<double>(g_now));
    };
    World world;
    const window_prax::PageHost pages{World::answer, &world, World::now, World::wall, &world};
    config.window_painter = window_prax::make_prax_painter(&pages);
    engine::UnifiedServerEngine server(config);
    const auto opened = server.open();
    if (!opened.ok()) throw std::runtime_error("server: " + opened.what);
    Desktop desktop(server, config);
    auto& window = desktop.window();
    auto& shell = desktop.shell();
    const auto alpha = desktop.tab("alpha");
    require(desktop.pump_until([&] { return shell.tab_strip().tabs().size() == 2; }), "the board's tab and alpha's");
    const auto board = shell.tab_strip().tabs().front();
    require(board.title == "Board" && shell.select_tab(board.tab_id, g_now).is_ok(), "the board is in front");

    std::uint64_t frame = 100000;
    // The page's colour, near its foot, where no card reaches.
    const auto colour = [&] {
        std::vector<std::uint8_t> rgba;
        g_now += 0.02;
        world.ms = world.ms.load() + 20;
        require(window.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", ++frame, kW, kH,
                                           rgba, 1.0f, nullptr, true).ok(), "a frame");
        const std::size_t at = ((kH - 4) * std::size_t{kW} + 4) * 4;
        return static_cast<std::uint32_t>(rgba[at] << 16 | rgba[at + 1] << 8 | rgba[at + 2]);
    };
    // Frames until the page has the colour; its own thread has a moment of real time between them, ten seconds at most.
    const auto turns = [&](std::uint32_t want) {
        for (int i = 0; i < 2000; ++i) {
            if (colour() == want) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    };
    // With nothing over it any more, long enough for what it had been told to show.
    const auto heard_nothing = [&] {
        for (int i = 0; i < 60; ++i) {
            (void)colour();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return colour() == kQuiet;
    };
    const auto key = [&](std::uint32_t sym, std::uint32_t modifiers = 0, ci::InputKind kind = ci::InputKind::key_down) {
        ci::Input in;
        in.kind = kind;
        in.key_sym = in.key_code = sym;
        in.modifiers = modifiers;
        window.route_input(in);
    };
    // As core sends it: the press, its text, the release.
    const auto type = [&](const std::string& text) {
        for (const char c : text) {
            key(static_cast<std::uint32_t>(c));
            ci::Input in;
            in.kind = ci::InputKind::text;
            in.text = std::string(1, c);
            window.route_input(in);
            key(static_cast<std::uint32_t>(c), 0, ci::InputKind::key_up);
        }
    };
    require(turns(kQuiet), "the page is drawn");

    // A secret asked for over it.
    std::vector<std::string> answers;
    require(server.secrets()->ask(alpha.session_id, "fixture", "oauth-token", "to sign in",
                                  [&](const signin::SecretReply& r) { answers.push_back(r.stored ? "stored" : r.reason); }).empty(),
            "alpha asks");
    desktop.pump();
    require(shell.secret_dialog().is_open() && shell.painter_cards() && shell.tab_strip().active_tab_id() == board.tab_id,
            "the card is over the board");
    (void)colour();
    auto told = window.window_host()->event_calls();
    type(kValue);
    require(shell.secret_dialog().card().pill.secret_bytes == kValue, "the field has the secret, all of it");
    require(window.window_host()->event_calls() == told, "and no script was told a key of it");
    key(kEnter);
    key(kEnter, 0, ci::InputKind::key_up);
    desktop.pump();
    require(!shell.secret_dialog().is_open() && answers == std::vector<std::string>{"stored"}, "Return sends it");
    require(heard_nothing(), "the page heard nothing of the secret");

    // The lock over it.
    shell.client_lock() = window::ClientLock(600.0, true);
    require(!shell.client_lock().draws_content(), "locked");
    (void)colour();
    told = window.window_host()->event_calls();
    type("Hunter 7!");
    require(window.window_host()->event_calls() == told, "a password typed blindly is told to no script");
    require(!shell.client_lock().draws_content(), "and unlocks nothing");
    shell.client_lock() = window::ClientLock(600.0, false);
    require(shell.client_lock().draws_content(), "unlocked");
    require(heard_nothing(), "nor to the page");

    // The server refused: the Disconnected card, over the page and over an AI's tab with two sessions.
    require(shell.set_tab_sessions(alpha.tab_id, {alpha.session_id, alpha.session_id + 1000}).is_ok(), "alpha has two sessions");
    sync::SyncVersion newer;
    newer.wire_major = newer.min_reader_major = 99;
    const auto alien = sync::wire::encode_frame(newer, sync::wire::MsgType::DeltaBatch, {});
    desktop.link().inject_server_to_window(sync::kChannelState, store::ByteSpan(alien));
    (void)colour();
    require(shell.disconnected_holds(), "the server is lost");
    type("lost");
    require(shell.select_tab(alpha.tab_id, g_now).is_ok(), "alpha's tab");
    (void)colour();
#if defined(__APPLE__)
    key(kDown, ci::mod::super);
#else
    key(kDown, ci::mod::alt);
#endif
    (void)colour();
    key(kDown);
    key(kEnter);
    require(shell.active_tab_menu() == window::TabMenuKind::None, "no session menu opens under the card");
    require(shell.tab_strip().active_tab()->session_id == alpha.session_id, "and none is picked");
    window.window_sync()->on_link_reconnected();
    require(desktop.pump_until([&] { return !shell.disconnected_holds(); }), "heard again");
    require(shell.select_tab(board.tab_id, g_now).is_ok(), "the board again");
    require(heard_nothing(), "the page heard nothing while the server was lost");

    // With nothing over it, it is typed into: what was quiet above could have been heard.
    type("x");
    require(turns(kHeard), "a key with nothing over it is the page's");
    server.close();
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "usage: engine_desktop_page_card_test <repo root>");
        run(argv[1]);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "engine_desktop_page_card_test: %s\n", e.what());
        return 1;
    }
    std::printf("engine_desktop_page_card_test: all checks passed\n");
    return 0;
}
