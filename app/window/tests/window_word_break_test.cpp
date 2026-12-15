#include "window_shell.h"

#include <cstdio>
#include <cstdlib>

using namespace nexus::app::window;

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "line %d: %s\n", __LINE__, #condition); \
        std::exit(1); \
    } \
} while (false)

int main() {
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 1000, 780);
    TabState tab;
    tab.tab_id = 1;
    tab.session_id = 100;
    tab.group = TabGroup::Ai;
    CHECK(shell.open_tab(tab).is_ok());
    CHECK(shell.select_tab(tab.tab_id, 0).is_ok());

    WidgetTree tree;
    WidgetNode composer;
    composer.kind = WidgetKind::Composer;
    composer.focusable = true;
    const auto id = tree.add_node(std::move(composer));
    shell.set_panel_tree(1, std::move(tree));
    shell.render_active_frame();
    shell.renderer().set_focused_widget_id(id);
    CHECK(shell.focused_composer_session() == 100);
    auto& draft = shell.draft_for_session(100);

    auto press = [&](KeyCode key, bool shift = false) {
        KeyEvent ev{key};
        ev.ctrl = true;
        ev.shift = shift;
        (void)shell.key_press(ev, 1);
    };
    auto reset = [&](std::string text, std::size_t at) {
        draft.text = std::move(text);
        draft.caret = draft.selection_anchor = at;
    };
    reset("alpha,\nβήτα  漢字", 0);
    press(KeyCode::Right);
    CHECK(draft.caret == 5 && draft.selection_anchor == 5);
    press(KeyCode::Right, true);
    CHECK(draft.caret == 15 && draft.selection_anchor == 5);
    press(KeyCode::Backspace);
    CHECK(draft.text == "alpha  漢字" && draft.caret == 5 && draft.selection_anchor == 5);
    press(KeyCode::Right);
    CHECK(draft.caret == draft.text.size());
    press(KeyCode::Backspace);
    CHECK(draft.text == "alpha  " && draft.caret == 7);
    press(KeyCode::Backspace);
    CHECK(draft.text.empty() && draft.caret == 0);
    press(KeyCode::Backspace);
    CHECK(draft.text.empty() && draft.caret == 0);

    reset("😀 can't 1,234.5 e\xcc\x81" "clair", 0);
    press(KeyCode::Right);
    CHECK(draft.caret == 10);
    press(KeyCode::Right);
    CHECK(draft.caret == 18);
    press(KeyCode::ForwardDelete);
    CHECK(draft.text == "😀 can't 1,234.5" && draft.caret == 18);

    reset("alpha\n—beta", 0);
    press(KeyCode::ForwardDelete);
    CHECK(draft.text == "\n—beta" && draft.caret == 0);
    press(KeyCode::ForwardDelete);
    CHECK(draft.text.empty());

    reset("漢字ひらがなカタカナ", 0);
    press(KeyCode::Right);
    CHECK(draft.caret == 6);
    press(KeyCode::Right);
    CHECK(draft.caret == 18);
    press(KeyCode::Left, true);
    CHECK(draft.caret == 6 && draft.selection_anchor == 18);

#if defined(__APPLE__)
    KeyEvent option{KeyCode::Left};
    option.alt = true;
    (void)shell.key_press(option, 2);
    CHECK(draft.caret == 0 && draft.selection_anchor == 0);
#endif
    CHECK(shell.open_tab_menu(tab.tab_id, TabMenuKind::Picker).is_ok());
    press(KeyCode::ForwardDelete);
    CHECK(draft.text == "漢字ひらがなカタカナ");
}
