#include "app/engine/window_band.h"

#include "app/broker/json.h"
#include "app/broker/ui_tool.h"
#include "app/engine/ui_layer_store.h"
#include "app/starlark/json_lite.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <optional>

namespace nexus::app::engine {

namespace {

const char* kind_name(window::TabGroup group) {
    switch (group) {
    case window::TabGroup::Dashboard: return "dashboard";
    case window::TabGroup::Ai: return "ai";
    case window::TabGroup::Terminal: return "terminal";
    }
    return "ai";
}

// The settings of the layer this window's sync holds, as JSON; {} for none.
std::string layer_settings_json(const sync::WindowSync* win) {
    if (win == nullptr) return "{}";
    const auto record = win->get(ui_layer_store::kLayerKind, ui_layer_store::kLayerKey);
    if (!record) return "{}";
    const auto document = ui_layer_store::record_text(*record);
    broker::JsonValue layer;
    std::string why;
    if (!document || !broker::parse_json(*document, layer, why)) return "{}";
    const auto* settings = layer.find("settings");
    return settings != nullptr && settings->is_object() ? broker::ui_json(*settings) : "{}";
}

}  // namespace

std::string window_band_state_json(const window::WindowShell& shell) {
    namespace jl = nexus::starlark::detail;
    const auto& strip = shell.tab_strip();
    std::string out = "{\"tabs\":[";
    bool first = true;
    for (const auto& tab : strip.tabs()) {
        out += first ? "" : ",";
        first = false;
        out += "{\"id\":\"" + std::to_string(tab.tab_id) + "\",\"kind\":\"" + kind_name(tab.group) + "\"";
        out += ",\"ai\":" + jl::json_escape(tab.group == window::TabGroup::Ai ? tab.title : std::string());
        out += ",\"title\":" + jl::json_escape(tab.title) + "}";
    }
    out += "],\"selected\":\"";
    out += strip.active_tab_id() != 0 ? std::to_string(strip.active_tab_id()) : std::string();
    return out + "\"}";
}

bool paint_window_band(WindowPainter& painter, const window::WindowShell& shell, const starlark::StarlarkHost& game,
                       const sync::WindowSync* win, const std::string& script_error, double time_s,
                       std::uint32_t width_px, std::uint32_t height_px, float scale, std::vector<std::uint8_t>& rgba,
                       std::string& error) {
    if (!shell.tab_header_shown()) {
        painter.drop(time_s);   // locked, or a dialog or scrim covers the header: the hand-drawn frame is shown
        return true;
    }
    if (rgba.size() < static_cast<std::size_t>(width_px) * height_px * 4u) {
        painter.drop(time_s);
        error = "the frame is smaller than its size";
        return false;
    }
    WindowPaint paint;
    paint.call_view = [&game](const std::string& module, const std::string& fn, const std::string& args,
                              std::string& out) {
        const auto result = game.call(module, fn, args);
        out = result.ok ? result.result_json : result.error;
        return result.ok;
    };
    paint.view_module = kWindowViewModule;
    paint.state_json = window_band_state_json(shell);
    paint.layer_json = layer_settings_json(win);
    paint.script_error = script_error;
    paint.time_s = time_s;
    paint.width_px = width_px;
    paint.height_px = height_px;
    paint.scale = scale > 0.0f ? scale : 1.0f;
    paint.rgba = rgba.data();
    if (painter.paint(paint, error)) return true;
    painter.drop(time_s);
    return false;
}

namespace {

std::uint64_t tab_id_of(const std::string& id) {
    std::uint64_t value = 0;
    const auto* end = id.data() + id.size();
    return std::from_chars(id.data(), end, value).ptr == end ? value : std::uint64_t{0};
}

// A tab the painter's strip moved, made the window's: the strip's place is turned into the window's order, and a move
// that would take the tab out of its group (dashboards, AIs, terminals) is refused, as v1's strips are one a group
// (v1.0.80 src/view.cpp strips, "Every contiguous group has its own strip"). Whether the move was made.
bool apply_move(window::WindowShell& shell, const WindowPointerResult& result) {
    const auto& [moved_id, to] = *result.moved_tab;
    const std::uint64_t id = tab_id_of(moved_id);
    const auto& tabs = shell.tab_strip().tabs();
    std::vector<std::uint64_t> order;   // the window's order without the moved tab
    std::optional<window::TabGroup> group;
    for (const auto& tab : tabs) {
        if (tab.tab_id == id) {
            group = tab.group;
        } else {
            order.push_back(tab.tab_id);
        }
    }
    std::vector<std::uint64_t> strip;   // the strip's tabs without the moved one
    for (const auto& s : result.moved_strip) {
        const std::uint64_t sid = tab_id_of(s);
        if (sid != id) strip.push_back(sid);
    }
    if (id == 0 || !group || to > strip.size()) return false;
    const auto group_of = [&tabs](std::uint64_t t) -> std::optional<window::TabGroup> {
        for (const auto& tab : tabs) {
            if (tab.tab_id == t) return tab.group;
        }
        return std::nullopt;
    };
    const auto at = [&order](std::uint64_t t) {
        return static_cast<std::size_t>(std::find(order.begin(), order.end(), t) - order.begin());
    };
    // The slot is between the strip's tab before it and the one after it; the tab keeps its group with either.
    const std::optional<std::uint64_t> before = to > 0 ? std::optional(strip[to - 1]) : std::nullopt;
    const std::optional<std::uint64_t> after = to < strip.size() ? std::optional(strip[to]) : std::nullopt;
    const bool with_before = before && group_of(*before) == group;
    const bool with_after = after && group_of(*after) == group;
    if (!with_before && !with_after) return false;
    const std::size_t index = with_after ? at(*after) : at(*before) + 1;
    if (index > order.size()) return false;
    return shell.tab_strip().move_tab(id, index).is_ok();
}

bool is_escape(const core::interface::Input& input) {
    return input.key_sym == 0xFF1Bu || input.key_sym == 27u;
}

}  // namespace

bool route_window_band_pointer(WindowPainter& painter, window::WindowShell& shell,
                               const core::interface::Input& input, double now_sec) {
    using core::interface::InputKind;
    WindowPointer event;
    switch (input.kind) {
    case InputKind::pointer_move: event.kind = WindowPointer::Kind::Move; break;
    case InputKind::pointer_down: event.kind = WindowPointer::Kind::Down; break;
    case InputKind::pointer_up: event.kind = WindowPointer::Kind::Up; break;
    case InputKind::pointer_cancel: event.kind = WindowPointer::Kind::Cancel; break;
    case InputKind::focus:
        // The window lost the focus: a press the painter held is cancelled (a drag goes back), its hover leaves, and
        // the shell hears of it too (engine.cpp route_input).
        if (!input.focused) (void)painter.cancel(now_sec, false);
        return false;
    case InputKind::key_down:
        // Escape during a drag in the band cancels the drag (the kit's own rule) and goes no further.
        return is_escape(input) && painter.cancel(now_sec, false);
    case InputKind::key_up:
    case InputKind::text:
    case InputKind::scroll:
    case InputKind::resize: return false;
    }
    if ((input.kind == InputKind::pointer_down || input.kind == InputKind::pointer_up) && input.button != 0) {
        return false;
    }
    // Read live, not from the last frame: a menu, popup, question or dialog opened since, or the lock, takes the
    // header's input away (the painter lets go of a press it held). The shell takes the event from here.
    if (!shell.tab_header_input_clear()) {
        (void)painter.cancel(now_sec, true);
        return false;
    }
    event.x = input.x;
    event.y = input.y;
    WindowPointerResult result;
    if (!painter.pointer(event, now_sec, result)) return false;
    // The painter's input is the window's activity, through the lock as a click's is (window_shell.cpp click): a lock
    // that refuses it (idle too long) takes nothing the painter chose, and a press asks to unlock.
    if (!shell.header_input(now_sec, event.kind == WindowPointer::Kind::Down
                                         ? window::WindowShell::HeaderInput::Press
                                         : window::WindowShell::HeaderInput::Passing)) {
        (void)painter.cancel(now_sec, false);
        return true;
    }
    // The kit selects the tab it dropped with the move, in one event: a move refused selects nothing either.
    if (result.moved_tab && !apply_move(shell, result)) return true;
    if (result.chosen_tab) {
        const std::uint64_t id = tab_id_of(*result.chosen_tab);
        if (id != 0) (void)shell.select_tab(id, now_sec);
    }
    if (result.clicked_selected && tab_id_of(*result.clicked_selected) == shell.tab_strip().active_tab_id()) {
        (void)shell.click_active_tab(now_sec);
    }
    return true;
}

bool route_window_band_key(WindowPainter& painter, window::WindowShell& shell, const core::interface::Input& input,
                           double now_sec) {
    using core::interface::InputKind;
    if (input.kind != InputKind::key_down && input.kind != InputKind::text) return false;
    // As the pointer: read live, a menu, popup, question or dialog open takes the strip's keys.
    if (!shell.tab_header_input_clear()) return false;
    // An AI's tab has a prompt and a terminal's a shell, which hold the keyboard whatever was clicked (v1.0.80
    // src/view.cpp: the prompt takes the focus back every round): Left and Right are the caret's there. Only a
    // dashboard's tab, with neither, leaves it to the strip.
    if (const auto* active = shell.tab_strip().active_tab();
        active == nullptr || active->group != window::TabGroup::Dashboard) {
        painter.blur();
        return false;
    }
    WindowKey key;
    key.repeated = input.repeated;
    // The keys a strip's tabs move with, unmodified (caps lock aside): X11 keysyms on Linux, AppKit's function-key
    // characters on macOS, virtual keys on Windows (as engine.cpp's session_switch_key). Platform translation, not a
    // choice: which key does what is the kit's (prKitTabStrip).
    const std::uint32_t modifiers = input.modifiers & ~core::interface::mod::caps_lock;
    if (input.kind == InputKind::key_down && modifiers == 0 && !input.composing) {
        switch (input.key_sym) {
#if defined(_WIN32)
        case 0x25u:
#endif
        case 0xFF51u:
        case 0xF702u: key.kind = WindowKey::Kind::Left; break;
#if defined(_WIN32)
        case 0x27u:
#endif
        case 0xFF53u:
        case 0xF703u: key.kind = WindowKey::Kind::Right; break;
        default: break;
        }
    }
    WindowPointerResult result;
    if (!painter.key(key, now_sec, result)) return false;
    // A key the strip takes is the window's activity, through the lock as the pointer's is.
    if (!shell.header_input(now_sec, window::WindowShell::HeaderInput::Key)) return true;
    if (result.chosen_tab) {
        std::uint64_t id = 0;
        const auto* end = result.chosen_tab->data() + result.chosen_tab->size();
        if (std::from_chars(result.chosen_tab->data(), end, id).ptr == end && id != 0) (void)shell.select_tab(id, now_sec);
    }
    return true;
}

}  // namespace nexus::app::engine
