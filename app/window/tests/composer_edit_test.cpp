#include "window_shell.h"

#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <utility>

using namespace nexus::app::window;

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "line %d: %s\n", __LINE__, #condition); \
        std::exit(1); \
    } \
} while (false)

int main(int argc, char** argv) {
    CHECK(argc == 2);
    const std::string_view scenario = argv[1];
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 1000, 780);
    CHECK(shell.open_ai_named_session(1, 101, "first", "").is_ok());
    CHECK(shell.select_tab(1, 0.0).is_ok());

    WidgetTree tree;
    WidgetNode composer;
    composer.kind = WidgetKind::Composer;
    composer.focusable = true;
    const auto id = tree.add_node(std::move(composer));
    shell.set_panel_tree(1, std::move(tree));
    (void)shell.render_active_frame(1);
    shell.renderer().set_focused_widget_id(id);
    CHECK(shell.focused_composer_session() == 101);
    const auto& draft = shell.draft_for_session(101);

    if (scenario == "quote") {
        // v1.0.80 prompt_quotes_test: Backspace touches the displayed quote's final newline.
        CHECK(shell.insert_committed_text("> red\n\n", 1));
        CHECK(draft.text == "> red\n\n" && draft.caret == 7 && !draft.has_selection());
        (void)shell.key_press(KeyEvent{KeyCode::Backspace}, 2);
        CHECK(draft.text.empty() && draft.caret == 0 && !draft.has_selection());
        return 0;
    }

    // A nonempty, freshly typed draft is outside history browsing. Check where the next letter lands.
    CHECK(shell.insert_committed_text("abc", 1));
    KeyEvent newline{KeyCode::Enter};
    newline.shift = true;
    (void)shell.key_press(newline, 2);
    CHECK(shell.insert_committed_text("def", 3));
    CHECK(draft.text == "abc\ndef" && draft.caret == 7 && !draft.has_selection());
    if (scenario == "up") {
        (void)shell.key_press(KeyEvent{KeyCode::Up}, 4);
        CHECK(shell.insert_committed_text("X", 5));
        CHECK(draft.text == "abcX\ndef" && draft.caret == 4 && !draft.has_selection());
    } else {
        CHECK(scenario == "down");
        (void)shell.key_press(KeyEvent{KeyCode::Home}, 4);
        CHECK(draft.caret == 0 && !draft.has_selection());
        (void)shell.key_press(KeyEvent{KeyCode::Down}, 5);
        CHECK(shell.insert_committed_text("X", 6));
        CHECK(draft.text == "abc\nXdef" && draft.caret == 5 && !draft.has_selection());
    }
}
