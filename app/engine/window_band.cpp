#include "app/engine/window_band.h"

#include "app/broker/json.h"
#include "app/broker/ui_tool.h"
#include "app/engine/ui_layer_store.h"
#include "app/starlark/json_lite.h"

#include <charconv>
#include <cmath>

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
    const auto& strip = shell.rendered_tab_strip();
    if (!strip.visible || strip.header_height <= 0.0f) return true;  // the game shows no tabs: nothing to paint
    if (rgba.size() < static_cast<std::size_t>(width_px) * height_px * 4u) {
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
    paint.state_json = window_band_state_json(shell);
    paint.layer_json = layer_settings_json(win);
    paint.script_error = script_error;
    paint.time_s = time_s;
    paint.width_px = width_px;
    paint.height_px = height_px;
    paint.scale = scale > 0.0f ? scale : 1.0f;
    paint.band_px = static_cast<std::uint32_t>(std::lround((strip.divider_y + strip.divider_height) * paint.scale));
    paint.rgba = rgba.data();
    return painter.paint(paint, error);
}

bool route_window_band_pointer(WindowPainter& painter, window::WindowShell& shell,
                               const core::interface::Input& input, double now_sec) {
    using core::interface::InputKind;
    WindowPointer event;
    switch (input.kind) {
    case InputKind::pointer_move: event.kind = WindowPointer::Kind::Move; break;
    case InputKind::pointer_down: event.kind = WindowPointer::Kind::Down; break;
    case InputKind::pointer_up: event.kind = WindowPointer::Kind::Up; break;
    case InputKind::pointer_cancel: event.kind = WindowPointer::Kind::Cancel; break;
    case InputKind::key_down:
    case InputKind::key_up:
    case InputKind::text:
    case InputKind::scroll:
    case InputKind::resize:
    case InputKind::focus: return false;
    }
    if ((input.kind == InputKind::pointer_down || input.kind == InputKind::pointer_up) && input.button != 0) {
        return false;
    }
    event.x = input.x;
    event.y = input.y;
    std::optional<std::string> chosen;
    if (!painter.pointer(event, now_sec, chosen)) return false;
    if (chosen) {
        std::uint64_t id = 0;
        const auto* end = chosen->data() + chosen->size();
        if (std::from_chars(chosen->data(), end, id).ptr == end && id != 0) (void)shell.select_tab(id, now_sec);
    }
    return true;
}

}  // namespace nexus::app::engine
