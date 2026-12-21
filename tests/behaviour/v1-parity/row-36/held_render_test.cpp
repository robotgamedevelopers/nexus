#include "widget_renderer.h"

#include <cstdio>
#include <utility>
#include <vector>

using namespace nexus::app::window;

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return 1; } } while (0)

int main() {
    WidgetRenderer renderer;
    WidgetTree tree;
    SessionTranscript history;
    history.append_person_message("sent");
    HideModeConfig mode{};
    const auto root = tree.add_node(WidgetNode{});
    WidgetNode scroll;
    scroll.kind = WidgetKind::Scroll;
    scroll.style.flex_grow = 1;
    scroll.transcript = &history;
    scroll.transcript_hide_mode = &mode;
    scroll.cursor_look = nexus::app::sync::CursorLook::Pulse;
    scroll.cursor_agents = 1;
    scroll.transcript_cursor_height = 28;
    scroll.held_preview = "first\n\nsecond";
    const auto id = tree.add_node(std::move(scroll), root);
    WidgetNode draft;
    draft.kind = WidgetKind::Composer;
    draft.style.fixed_h = 48;
    draft.focusable = true;
    draft.text = "next";
    draft.caret_offset = draft.selection_anchor = draft.text.size();
    const auto editor = tree.add_node(std::move(draft), root);
    renderer.set_focused_widget_id(editor);
    const ClientLock lock(600, false);
    ResponsiveMetrics metrics;
    metrics.content_right = 600;
    metrics.content_bottom = 400;

    struct Sample {
        std::vector<float> dashes;
        float first = -1, second = -1;
        std::uint32_t ink = 0;
        int carets = 0;
        float caret_x = -1;
        unsigned caret_alpha = 0;
        float lamp = -1;
    };
    const auto sample = [&](unsigned step) {
        Sample s;
        const auto frame = renderer.render_frame(tree, nullptr, 0, lock, metrics, step);
        for (std::size_t i = 0; i < frame.cmd_count; ++i) {
            const auto& cmd = frame.cmds[i];
            if (cmd.kind == DrawCmdKind::FillRect && cmd.rgba == 0xFF801FFFu) {
                s.dashes.push_back(cmd.rect.x);
                s.dashes.push_back(cmd.rect.w);
            }
            if (cmd.kind == DrawCmdKind::PromptCaret) {
                ++s.carets;
                s.caret_alpha = cmd.rgba & 255u;
                if (cmd.widget_id == editor && cmd.aux_u32 == 4) s.caret_x = cmd.rect.x;
            }
            if (cmd.kind == DrawCmdKind::KnightRiderLamp) s.lamp = cmd.aux_f32;
            if (cmd.text == "first") s.first = cmd.rect.y;
            if (cmd.text == "second") {
                s.second = cmd.rect.y;
                s.ink = cmd.rgba;
            }
        }
        return s;
    };
    const auto initial = sample(0);
    CHECK(initial.carets == 1 && initial.caret_x >= 0 && initial.first > 0);
    const auto opposite = sample(45);
    CHECK(initial.caret_alpha == 255 && opposite.caret_alpha > 0 && opposite.caret_alpha < 255);
    CHECK(initial.lamp > 0 && opposite.lamp > initial.lamp);
    CHECK(initial.second - initial.first == 2 * SessionTranscript::kViewportLineHeight);
    CHECK(!renderer.transcript_viewport_at(tree, 500, initial.first));
    CHECK(renderer.transcript_viewport_at(tree, 500, 50));
    CHECK(initial.dashes.size() > 10);
    CHECK(sample(60).dashes != initial.dashes);
    CHECK(sample(120).dashes == initial.dashes);
    CHECK(sample(84).ink < initial.ink);
    CHECK(sample(168).ink == initial.ink);
    renderer.set_prompt_motion(false);
    CHECK(sample(45).caret_alpha == 255 && sample(0).lamp == 1);
    CHECK(sample(84).ink == initial.ink && sample(60).dashes == initial.dashes);
    tree.nodes_mut()[id].held_preview.clear();
    const auto released = sample(84);
    CHECK(released.carets == 1 && released.caret_x == initial.caret_x);
    CHECK(released.dashes.empty() && released.first < 0 && released.second < 0);
    CHECK(renderer.transcript_viewport_at(tree, 500, initial.first));
    CHECK(history.committed_entries().size() == 1);
    return 0;
}
