// The boxes: `panel`, `row`, `column`, `scroll` and `layer`, each with children.
//
//   gap, padding (all sides) or padding_top, padding_right, padding_bottom, padding_left      px
//   align ("stretch", "start", "center", ...), justify ("start", "space_between", ...)        of its children
//   overflow ("visible", "clip", "scroll", "scroll_y"), wrap                                  of its content
//   background (a panel's: one of the kit's, "app", "panel", "raised", ...), fill (#rrggbb[aa]), radius (px)
//   level: a whole number, its place in the stack where boxes overlap: a higher one is over a lower one, and any over
//     what gives none
//   border: {"top": {"width", "color"}, "right", "bottom", "left"}
//   and where it sits (place.h)
//
// A `panel` lays its children in a column. A `scroll` is a column the wheel scrolls down. A `layer` covers the whole
// window, over everything drawn before it, and takes no pointer itself: what it holds does.
#pragma once

#include "element.h"

#include <memory>

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_panel();
std::unique_ptr<Element> make_row();
std::unique_ptr<Element> make_column();
std::unique_ptr<Element> make_scroll();
std::unique_ptr<Element> make_layer();

}  // namespace nexus::app::window_prax
