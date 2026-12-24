// The help sheet (/help): what the card over the darkened window holds, the slash commands and the keyboard side by
// side, each grouped by function (v1.0.80 src/help_sheet.*, src/view.cpp helpSheet). The game gives it as data, made
// from the live command table and bindings (scripts/views/window_help.star help_sheet); this measures it, plans its
// columns for the window's size (help_plan.h) and scrolls it when it does not fit.
//
//   sheet     {"title", "intro", "close": {"keys", "text"}, "sections": [{"title", "groups": [{"title", "rows":
//             [{"keys", "text"}]}]}], "layout": {...}, "colors": {...}}
//   radius    the card's corner, px; the sheet's own background fills it
//   scale     the text scale, 1 when it is left out
//
// It takes the keys that scroll (the arrows, Page Up and Down, Space, Home, End) and the wheel wherever the pointer is;
// every other input is the game's to refuse.
#pragma once

#include "element.h"

#include <memory>

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_help_sheet();

}  // namespace nexus::app::window_prax
