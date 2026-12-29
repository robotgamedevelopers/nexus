// A seeded walk over the real window host and the real window shell (window_host.h, key_order.h), for
// app/engine/models/EngineWindowKeysTrace.tla: what can have the keys opens and closes, and a key goes down, repeats,
// types and comes up, an input method composes, and something is pasted; after every step, who has the keys and who was
// given the input. The painter is a made-up one that says which of its parts are open and is told who has the keys.
//
//   app_engine_window_keys_walk <seed> <steps> <out.tla> [--faulty-<name>]
#include "app/engine/window_host.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace ci = nexus::core::interface;
using namespace nexus::app;
using engine::KeyHolder;

class Parts final : public engine::WindowPainter {
public:
    bool show(const std::string&, const std::string&, std::string&) override { return true; }
    bool paint(const engine::WindowPaint& f, Events&, std::string&) override {
        f.rgba->assign(static_cast<std::size_t>(f.width_px) * f.height_px * 4u, 1);
        return true;
    }
    bool input(const ci::Input& e, double, Events&) override {
        ++told;
        if (e.kind != ci::InputKind::key_down || !opens) return false;
        menu = KeyHolder::SessionMenu;
        return true;
    }
    bool focused_input(const ci::Input&, double, Events&) override {
        ++told;
        return true;
    }
    bool holds_press() const override { return false; }
    void cancel(double, bool, bool) override {}
    void forget() override {}
    engine::WindowOutput output() const override { return {}; }
    bool draws_menus() const override { return true; }
    bool wants_frame(double) const override { return false; }
    engine::KeysOpen keys_open() const override {
        engine::KeysOpen open;
        if (menu != KeyHolder::Window) open.set(menu);
        open.set(KeyHolder::Page, page);
        open.set(KeyHolder::FindBar, find);
        return open;
    }
    void keys_go_to(KeyHolder now) override { holder = now; }

    KeyHolder menu = KeyHolder::Window, holder = KeyHolder::Window;   // Window: no menu
    bool page = false, find = false, opens = false;
    int told = 0;
};

constexpr const char* kGame =
    "def frame(state, layer = {}):\n    return {\"theme\": {}, \"view\": {\"key\": \"x\"}}\n"
    "def with_error(view, error, layer = {}):\n    return view\n"
    "def event(state, event, layer = {}):\n    return []\n";

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::mt19937_64 rng(std::strtoull(argv[1], nullptr, 10));
    const int steps = std::atoi(argv[2]);
    const bool faulty = argc > 4 && std::strncmp(argv[4], "--faulty", 8) == 0;

    const fs::path root = fs::current_path() / "keys_walk_game";
    fs::create_directories(root / "scripts" / "views");
    std::ofstream(root / "scripts" / "views" / "window.star", std::ios::binary | std::ios::trunc) << kGame;
    nexus::starlark::CapabilityHost capabilities;
    nexus::starlark::StarlarkHost game{capabilities};
    if (!game.load_game_tree(root.string()).ok) return 3;
    window::WindowShell shell{window::ChromeConfig{}, window::PlatformAuthKind::LinuxPamPolkit, 600.0, false};
    shell.set_viewport(window::FormFactor::Desktop, 640, 360);
    const auto painter = std::make_shared<Parts>();
    engine::WindowHost host{painter};
    // 1: an AI's, with a prompt; 2: a terminal's; 3: a dashboard's, with a page ("page") or with none ("window").
    for (std::uint64_t id = 1; id <= 3; ++id) {
        window::TabState t;
        t.tab_id = id;
        t.group = id == 1 ? window::TabGroup::Ai : id == 2 ? window::TabGroup::Terminal : window::TabGroup::Dashboard;
        t.session_id = id == 1 ? 10 : 0;
        t.title = "t" + std::to_string(id);
        if (!shell.open_tab(t).is_ok()) return 3;
    }
    double now = 0.0;
    const auto context = [&] {
        engine::WindowHost::Context c{shell, game};
        c.time_s = now;
        return c;
    };
    std::string tab = "window";
    const auto settle = [&] {
        // The conversation's page as the workspace makes it, as far as the keys go: a prompt.
        window::WidgetTree tree;
        if (tab == "prompt") {
            window::WidgetNode panel;
            panel.id = 1;
            window::WidgetNode composer;
            composer.id = 2;
            composer.kind = window::WidgetKind::Composer;
            composer.focusable = true;
            composer.session_id = 10;
            const auto root = tree.add_node(panel);
            (void)tree.add_node(composer, root);
        }
        shell.set_panel_tree(1, std::move(tree));
        (void)shell.render_active_frame(0, nullptr, {}, true);
        std::vector<std::uint8_t> rgba(4 * 4 * 4);
        std::string error;
        return host.paint(context(), 4, 4, 1.0f, rgba, error);
    };
    const auto select = [&](const std::string& to) {
        tab = to;
        painter->page = to == "page";
        painter->find = false;
        painter->menu = KeyHolder::Window;
        shell.close_tab_menu();
        return shell.select_tab(to == "prompt" ? 1 : to == "terminal" ? 2 : 3, now).is_ok();
    };
    if (!select("window") || !settle()) return 3;

    bool lock = false, secret = false, help = false, lost = false, held = false, composing = false, picker = false;
    const auto covered = [&] { return lock || secret || help || lost; };
    const auto menu_open = [&] {
        return painter->menu != KeyHolder::Window || shell.active_tab_menu() != window::TabMenuKind::None || picker;
    };

    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    out << "---- MODULE EngineWindowKeysTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n";
    int records = 0;
    for (int tries = 0; records < steps && tries < steps * 50; ++tries) {
        std::string op, to = "none";
        now += 0.01;
        const auto give = [&](ci::InputKind kind, const char* name, const std::string& text = {}, bool repeated = false, bool composed = false) {
            op = name;
            ci::Input in;
            in.kind = kind;
            in.key_sym = in.key_code = 'k';
            in.text = text;
            in.repeated = repeated;
            in.composing = composed;
            const int told = painter->told;
            const auto before = host.key_holder();
            (void)host.input(context(), in);
            const auto given = host.key_given();
            to = given ? engine::key_holder_name(*given) : "nobody";
            // What the painter was given is what the host says.
            return painter->told == told || (given && *given == before);
        };
        // What opens, more seldom than an input.
        const auto over = [&](bool& flag, const char* name) {
            flag = !flag;
            op = std::string(flag ? "open_" : "close_") + name;
            if (flag) painter->menu = KeyHolder::Window;   // as the menus do under a card (window_menus.star "blocked")
            if (flag && (std::strcmp(name, "secret") == 0 || std::strcmp(name, "lost") == 0)) picker = false;   // it goes by itself
        };
        bool ok = true;
        switch (rng() % 24u) {
        case 0:
            over(lock, "lock");
            shell.client_lock() = window::ClientLock(600.0, lock);
            break;
        case 1:
            if (lock && picker) continue;   // it goes once the window is open again: a step of its own, and not one here
            over(secret, "secret");
            if (secret) ok = shell.open_secret_prompt(shell.tab_strip().active_tab_id(), "ada", "fixture", "key").is_ok();
            else (void)shell.cancel_secret_dialog();
            break;
        case 2:
            if (lock) continue;   // help opens by its action, which a locked window does not take
            over(help, "help");
            shell.set_help(help);
            break;
        case 3:
            if (lock && picker) continue;
            over(lost, "lost");
            shell.set_link_refusal(lost ? "another wire" : "");
            break;
        case 4: {
            if (covered() || menu_open()) continue;
            const auto which = rng() % 4u;
            if (which == 3) {
                if (tab != "prompt") continue;
                op = "open_picker";
                picker = true;
                ok = shell.open_picker("model").is_ok();
                break;
            }
            op = which == 0 ? "open_hand_menu" : which == 1 ? "open_session_menu" : "open_image_menu";
            if (which == 0) ok = shell.open_tab_menu(shell.tab_strip().active_tab_id(), window::TabMenuKind::AccountMenu).is_ok();
            else painter->menu = which == 1 ? KeyHolder::SessionMenu : KeyHolder::ImageMenu;
            break;
        }
        case 5:
            if (!menu_open()) continue;
            op = "close_menu";
            painter->menu = KeyHolder::Window;
            shell.close_tab_menu();
            shell.close_picker();
            picker = false;
            break;
        case 6:
        case 7: {
            const char* const names[] = {"page", "terminal", "prompt", "window"};
            const std::string next = names[rng() % 4u];
            if (next == tab || covered()) continue;
            op = "tab_" + next;
            picker = false;     // it is its tab's
            ok = select(next);
            break;
        }
        case 8:
            if (tab != "prompt" || covered() || menu_open()) continue;
            painter->find = !painter->find;
            op = painter->find ? "find_on" : "find_off";
            break;
        case 9:
        case 10:
        case 11: {
            if (held) continue;
            painter->opens = !covered() && !menu_open() && rng() % 4u == 0;
            const bool opens = painter->opens;
            held = true;
            ok = give(ci::InputKind::key_down, opens ? "down_opens" : "down");
            painter->opens = false;
            break;
        }
        case 12:
        case 13:
            if (!held) continue;
            ok = give(ci::InputKind::key_down, "repeat", {}, true);
            break;
        case 14:
        case 15:
            if (!held) continue;
            held = false;
            ok = give(ci::InputKind::key_up, "up");
            break;
        case 16:
        case 17:
        case 18:
            composing = false;
            ok = give(ci::InputKind::text, "text", "k");
            break;
        case 19:
            composing = true;
            ok = give(ci::InputKind::text, "compose", "ni", false, true);
            break;
        case 20:
            if (!composing) continue;
            composing = false;
            ok = give(ci::InputKind::text, "compose_end", {}, false, true);
            break;
        case 21:
        case 22: ok = give(ci::InputKind::paste, "paste", "words"); break;
        default: {
            op = "blur";
            held = composing = false;
            ci::Input in;
            in.kind = ci::InputKind::focus;
            in.focused = false;
            (void)host.input(context(), in);
            break;
        }
        }
        if (!ok) {
            std::fprintf(stderr, "app_engine_window_keys_walk: step %d (%s) could not be done, or was told to another\n", records, op.c_str());
            return 4;
        }
        if (!settle() || painter->holder != host.key_holder()) {
            std::fprintf(stderr, "app_engine_window_keys_walk: step %d (%s): the painter was not told who has the keys\n", records, op.c_str());
            return 4;
        }
        std::string has = engine::key_holder_name(host.key_holder());
        if (faulty && records == 0) has = "secret";
        out << (records++ > 0 ? ",\n" : "") << "    [op |-> \"" << op << "\", to |-> \"" << to << "\", holder |-> \"" << has << "\"]";
    }
    out << "\n>>\n====\n";
    std::printf("app_engine_window_keys_walk seed=%s records %d\n", argv[1], records);
    return records == steps ? 0 : 4;
}
