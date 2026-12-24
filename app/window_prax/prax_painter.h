// The Prax window as the window engine's painter (app/engine/window_painter.h): the header of the window, drawn by
// Prax's kit from scripts/views/window_tabs.star, over the frame (roadmap row 4.3, part 2). Plain C++17.
#pragma once

#include "app/engine/window_painter.h"

#include <memory>

namespace nexus::app::window_prax {

// A painter that keeps the last good layer and view: a settings layer that does not resolve is drawn as the last one
// that did, and a view that fails to run as the last one that ran, with its error in the game's words (with_error).
std::shared_ptr<engine::WindowPainter> make_prax_painter();

// The same, owned by the caller: the window module's export (window_module.cpp) hands it over a C boundary.
engine::WindowPainter* new_prax_painter();

}  // namespace nexus::app::window_prax
