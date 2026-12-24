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

// The game's entry module for the window: the only module of the game the engine names (window.star says why).
inline constexpr char kWindowViewModule[] = "scripts/views/window.star";

// The settings of the layer this window's sync holds, as JSON; {} for none.
std::string window_layer_settings_json(const sync::WindowSync* win);

// The window's own state as the game reads it: its tabs in the strip's order, each {"id", "kind", "ai", "title"}, and
// the selected tab's id. Synced facts the game reads itself (sync_facts).
std::string window_band_state_json(const window::WindowShell& shell);

// Paints the game's band over the frame `rgba` (RGBA8, width_px x height_px) through `painter`, when the shell showed
// its header with no lock and no dialog covering it; otherwise the painter drops its band and takes no input.
// `time_s` is the window's clock, in seconds.
bool paint_window_band(WindowPainter& painter, const window::WindowShell& shell, const starlark::StarlarkHost& game,
                       const sync::WindowSync* win, const std::string& script_error, double time_s,
                       std::uint32_t width_px, std::uint32_t height_px, float scale, std::vector<std::uint8_t>& rgba,
                       std::string& error);

// Whether the painter takes the input: a pointer event in its band while the header takes input (read live:
// unlocked, no dialog, question, menu or popup), through the lock as a click; or Escape during its drag. A tab chosen
// is selected in the shell; a click on the selected tab is the shell's (its session menu); a tab dragged within its
// group is moved there, and a move out of its group is refused. Focus lost cancels a press it held.
bool route_window_band_pointer(WindowPainter& painter, window::WindowShell& shell,
                               const core::interface::Input& input, double now_sec);

// Whether the painter takes the key: a strip's own key while one of its tabs has the keyboard. A tab chosen with it is
// selected in the shell. Any other key or text takes the keyboard from the strip and goes on to the shell.
bool route_window_band_key(WindowPainter& painter, window::WindowShell& shell, const core::interface::Input& input,
                           double now_sec);

}  // namespace nexus::app::engine
