// The header's row, as v1.0.80 lays it out (src/view.cpp strips): the strips of tabs share one place that scrolls
// sideways, and one text (the clock) stands at the row's end. `scripts/views/window_tabs.star` describes it.
//
//   height, fill
//   children             the strips, and what stands among them (a group's name, a button), left to right
//   lane_width, gap      px: the tabs' place has this width and `gap` follows it, where a screen's camera housing cuts
//                        the row in two; without lane_width the tabs have the row but for the trailing text
//   trailing             {"text", "role", "tone", "ink", "size", "margin_left", "margin_right", "margin_top"}: one line,
//                        cut and never wrapped; `size` sets its role's face at another size
//
// A tab dropped on another of its strips (tab_strip.h "exchange") is said to the game, and moves nowhere until the game's
// next tree has it there:
//   {"kind": "tab_received", "strip", "id", "to"}    `strip` is the one it was dropped on, `to` its place there
//
// What only the layout knows is decided here, with v1's arithmetic:
//   - the selected tab is scrolled into sight when it, its place or the room for the tabs changed, and only then, so
//     that the row never fights the person's own scrolling;
//   - a row too narrow for the selected tab and the trailing text gives the tab its width first;
//   - the keyboard focus rests on no tab but the selected one;
//   - after a key chose a tab, the others show no hover until the pointer moves (the pointer had not chosen them).
#pragma once

#include "element.h"

#include <memory>

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_tab_row();

}  // namespace nexus::app::window_prax
