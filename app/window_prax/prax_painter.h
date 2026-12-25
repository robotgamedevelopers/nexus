// The Prax window as the window engine's painter (app/engine/window_painter.h; roadmap row 4.3): the whole window, drawn
// by Prax's kit from the tree of scripts/views/window.star. Plain C++17.
#pragma once

#include "app/engine/window_painter.h"

#include <memory>

namespace nexus::app::window_prax {

struct PageHost;   // page/page_view.h

// `pages`: a test's network and clocks for a dashboard's page, outliving the painter; null for the system's.
std::shared_ptr<engine::WindowPainter> make_prax_painter(const PageHost* pages = nullptr);

// The same, owned by the caller: the window module's export (window_module.cpp) hands it over a C boundary.
engine::WindowPainter* new_prax_painter();

}  // namespace nexus::app::window_prax
