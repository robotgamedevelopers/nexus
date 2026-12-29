// A seeded walk over the vault's pages in the real window and server engines (app/engine/window_secret_card.cpp), for
// app/engine/models/VaultCardTrace.tla: commands, a value sent, cards put away, an AI's ask, another tab, the lock, and
// beats; after every step, the page, the shell's card and dialog, and whether a value is held for showing.
//
//   app_engine_vault_card_walk <seed> <steps> <out.tla> [--faulty-<name>]
#include "desktop_test_harness.h"

#include "app/engine/secret_service.h"
#include "app/engine/window_actions.h"
#include "app/engine/window_secrets.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <memory>
#include <random>
#include <string>

namespace {

using namespace nexus::app;
using test::require;

// A painter that draws every tree, so that the game's cards are the shell's.
struct Draws final : engine::WindowPainter {
    bool show(const std::string&, const std::string&, std::string&) override { return true; }
    bool paint(const engine::WindowPaint& f, Events&, std::string&) override {
        f.rgba->assign(static_cast<std::size_t>(f.width_px) * f.height_px * 4u, 1);
        return true;
    }
    bool input(const nexus::core::interface::Input&, double, Events&) override { return false; }
    bool focused_input(const nexus::core::interface::Input&, double, Events&) override { return false; }
    bool holds_press() const override { return false; }
    void cancel(double, bool, bool) override {}
    void forget() override {}
    engine::WindowOutput output() const override { return {}; }
    bool wants_frame(double) const override { return false; }
};

int walk(const std::string& root, std::uint64_t seed, int steps, const char* path, bool faulty) {
    test::Scratch state("nexus-vault-walk");
    (void)test::write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"default":"fixture","admin":true}]})");
    test::PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock(1'700'000'000'000ULL);
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b8da";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.window_painter = std::make_shared<Draws>();
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "a server");
    test::Desktop desktop(server, config);
    const auto alpha = desktop.tab("alpha");
    desktop.open_board();       // the tab that is none of the AI's
    desktop.select(alpha);
    auto& window = desktop.window();
    auto& shell = desktop.shell();
    auto& secrets = *window.secrets();
    const auto act = [&](const char* name) {
        (void)engine::run_window_actions({shell, 0.0, window.window_sync(), &window}, std::string("[{\"do\":\"") + name + "\"}]");
    };
    const auto send = [&] {
        (void)shell.secret_dialog().insert_text("fake-value-of-an-entry");
        act("card_accept");
    };
    // The entry that is there to be shown.
    require(window.open_vault("set", "THERE"), "a first entry");
    send();
    desktop.pump();
    require(secrets.vault().page == engine::WindowSecrets::VaultPage::None, "kept");

    std::mt19937_64 rng(seed);
    bool ask = false, tab = true, locked = false, unlocked_since = false;
    int reads = 0, saves = 0, waits = 0;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << "---- MODULE VaultCardTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n";
    int records = 0;
    while (records < steps) {
        using Page = engine::WindowSecrets::VaultPage;
        const auto& dialog = shell.secret_dialog();
        const bool card = shell.vault_card();
        const Page page = secrets.vault().page;
        std::string op;
        // Mostly the pages; away from them, mostly the way back.
        unsigned pick = static_cast<unsigned>(rng() % 20u);
        if (!tab && pick < 5) pick = 11;
        else if (locked && pick < 10) pick = 12;
        switch (pick) {
        case 0:
        case 1:
        case 2:
        case 3:
        case 4:
        case 5: {
            // Nothing in the prompt's way, nor put away since the last beat: the person types a command.
            if (!tab || locked || unlocked_since || card || dialog.is_open() || page != Page::None) continue;
            constexpr const char* kOps[][3] = {{"open_names", "names", ""}, {"open_show", "show", "THERE"}, {"open_missing", "show", "MISSING"},
                                               {"open_set", "set", "OTHER"}, {"open_taken", "set", "ACCT_FIXTURE_OAUTH_TOKEN"}};
            const auto& one = kOps[rng() % 5u];
            op = one[0];
            require(window.open_vault(one[1], one[2]), "a page opens");
            break;
        }
        case 6:
        case 7:
        case 8:
            if (page != Page::Write || !dialog.is_open() || locked) continue;
            op = "save";
            send();
            ++saves;
            break;
        case 9:
            if (locked || (!card && !dialog.is_open())) continue;
            op = "dismiss";
            act("card_dismiss");
            break;
        case 10:
            if (ask) continue;
            op = "ask";
            clock.advance(60'000);   // not among the few a minute an AI may make
            require(server.secrets()->ask(alpha.session_id, "fixture", "oauth-token", "", [&](const signin::SecretReply&) { ask = false; }).empty(), "asked");
            ask = true;
            break;
        case 11:
            tab = !tab;
            op = tab ? "tab" : "tab_away";
            require(shell.select_tab(tab ? alpha.tab_id : 1, 0.0).is_ok(), "a tab");
            break;
        case 12:
            locked = !locked;
            unlocked_since = true;    // the window hears of it with its next beat
            op = locked ? "lock" : "unlock";
            shell.client_lock() = window::ClientLock(1e12, locked);
            break;
        default:
            op = "beat";
            unlocked_since = false;
            desktop.pump(6);
            break;
        }
        const auto& now = secrets.vault();
        constexpr const char* kPages[] = {"none", "waiting", "saving", "names", "read", "write", "message"};
        const std::string shown = !dialog.is_open() ? "none" : dialog.card().request_id.rfind("vault-", 0) == 0 ? "page" : "ask";
        bool value = !locked && !secrets.vault_value().empty();
        if (locked && now.page == Page::Read) value = true;     // its accessor is empty at once; the page goes with the beat
        if (faulty && records == 3) value = !value;
        reads += now.page == Page::Read;
        waits += ask && now.page != Page::None;
        out << (records++ > 0 ? ",\n" : "") << "    [op |-> \"" << op << "\", page |-> \"" << kPages[static_cast<int>(now.page)]
            << "\", card |-> " << (shell.vault_card() ? "TRUE" : "FALSE") << ", dialog |-> \"" << shown << "\", ask |-> "
            << (ask ? "TRUE" : "FALSE") << ", held |-> " << (dialog.held() ? "TRUE" : "FALSE") << ", value |-> " << (value ? "TRUE" : "FALSE") << "]";
    }
    out << "\n>>\n====\n";
    std::printf("app_engine_vault_card_walk seed=%llu records %d, shown %d, saved %d, asks held back %d\n",
                static_cast<unsigned long long>(seed), records, reads, saves, waits);
    server.close();
    return faulty || (reads > 0 && saves > 0 && waits > 0) ? 0 : 1;     // a walk that met none of these checks too little
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    try {
        const bool faulty = argc > 4 && std::strncmp(argv[4], "--faulty", 8) == 0;
        return walk(NEXUS_TEST_REPO_ROOT, std::strtoull(argv[1], nullptr, 10), std::atoi(argv[2]), argv[3], faulty);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "app_engine_vault_card_walk: %s\n", e.what());
        return 1;
    }
}
