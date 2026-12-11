#include "engine/engine.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

using namespace nexus::app::engine;
using namespace nexus::app::window;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
        std::abort();
    }
}

#define CHECK(cond) check_impl((cond), #cond, __LINE__)

KeyEvent make_cmd(KeyCode kc, bool shift = false, bool mac = true) {
    KeyEvent ev{};
    ev.key = kc;
    ev.super_or_cmd = mac;
    ev.ctrl = !mac;
    ev.shift = shift;
    ev.mac_mode = mac;
    return ev;
}

}  // namespace

int main() {
    // Production UnifiedWindowEngine::open() with NO test hook loads bindings live from
    // game/views/bindings.star (synced with policy/rules/client/window.star::_WINDOW_KEYS).
    EngineConfig cfg{};
    cfg.repo_root = NEXUS_REPO_ROOT;
    UnifiedWindowEngine win(cfg);
    const auto st = win.open();
    CHECK(st.ok());

    auto& sh = win.shell();
    CHECK(sh.key_press(make_cmd(KeyCode::CharK, false), 1.0).kind == UiActionKind::ShortcutQuickSwitcher);
    CHECK(sh.key_press(make_cmd(KeyCode::CharK, true), 2.0).kind == UiActionKind::ShortcutQuickSwitcher);
    CHECK(sh.key_press(make_cmd(KeyCode::CharF, false), 3.0).kind == UiActionKind::ShortcutFind);
    CHECK(sh.key_press(make_cmd(KeyCode::CharF, true), 4.0).kind == UiActionKind::ShortcutFind);
    CHECK(sh.key_press(make_cmd(KeyCode::CharT, true), 5.0).kind == UiActionKind::ShortcutUndoCloseTab);
    CHECK(sh.key_press(make_cmd(KeyCode::CharT, false), 6.0).kind == UiActionKind::ShortcutNewTerminal);
    CHECK(sh.key_press(make_cmd(KeyCode::CharW, false), 7.0).kind == UiActionKind::ShortcutCloseTab);
    CHECK(sh.key_press(make_cmd(KeyCode::CharW, true), 8.0).kind == UiActionKind::ShortcutCloseTab);
    CHECK(sh.key_press(make_cmd(KeyCode::CharH, false), 9.0).kind == UiActionKind::ShortcutToggleHideMode);
    CHECK(sh.key_press(make_cmd(KeyCode::CharH, true), 10.0).kind == UiActionKind::ShortcutToggleHideMode);

    // Locked keys (Command+H, Escape, Command+Escape stop) cannot be taken over.
    CHECK(!sh.load_key_bindings_config(R"({"window_keys":{"Command+Escape":"find"}})"));
    CHECK(!sh.load_key_bindings_config(R"({"window_keys":{"Command+H":"quick_switcher"}})"));
    CHECK(sh.key_bindings().matches_dismiss(KeyEvent{KeyCode::Escape, false, false, false, false, true}));

    std::printf("PASS app_window_startup_bindings_test\n");
    return 0;
}
