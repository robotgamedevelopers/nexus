// The window engine's side of its painter (app/engine/window_painter.h; roadmap row 4.3, part 2): what the engine hands
// the painter each frame (the window's own state and the settings layer), and the pointer events it lets the painter
// take. Kept out of engine.cpp, which only calls these two.
#pragma once

#include "app/engine/window_painter.h"
#include "app/starlark/starlark.h"
#include "app/sync/sync.h"
#include "app/window/window_shell.h"
#include "core/interface/interface.h"

#include <cstdint>
#include <string>
#include <vector>

namespace nexus::app::engine {

// The window's own state as the game reads it: its tabs in the strip's order, each {"id", "kind", "ai", "title"}, and
// the selected tab's id. Window state, not synced facts: synced facts the game reads itself (sync_facts).
std::string window_band_state_json(const window::WindowShell& shell);

// Paints the header band of the frame `rgba` (RGBA8, width_px x height_px) through `painter`, over what the hand-drawn
// window drew there. The band is the strip's header as the shell laid it out.
bool paint_window_band(WindowPainter& painter, const window::WindowShell& shell, const starlark::StarlarkHost& game,
                       const sync::WindowSync* win, const std::string& script_error, double time_s,
                       std::uint32_t width_px, std::uint32_t height_px, float scale, std::vector<std::uint8_t>& rgba,
                       std::string& error);

// Whether the painter takes the pointer event; a tab chosen with it is selected in the shell.
bool route_window_band_pointer(WindowPainter& painter, window::WindowShell& shell,
                               const core::interface::Input& input, double now_sec);

}  // namespace nexus::app::engine
