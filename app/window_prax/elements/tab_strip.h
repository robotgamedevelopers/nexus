// A strip of tabs, as v1.0.80 draws one (src/view.cpp strip): the kit's tab strip, whose selection and order follow the
// game's tree. `scripts/views/window_tabs.star` describes it, field by field.
//
// What it says to the game (window.star event):
//   {"kind": "tab_chosen", "strip", "id"}             a click on a tab the tree does not select, or Left or Right
//   {"kind": "tab_clicked", "strip", "id"}            a click, with no drag, on the one it does
//   {"kind": "tab_moved", "strip", "id", "to", "order"}  a tab dragged to place `to`, counted without it; `order` is the
//                                                     strip's tabs in the tree's order. The kit chose it too: no
//                                                     tab_chosen follows
//   {"kind": "strip_end", "strip", "key"}             Left ("left") on the first tab or Right ("right") on the last
//
// A click gives a tab the keyboard, and Left and Right then step between tabs, on the press only (v1: "one press per
// change"). Any other key goes on to the window, and the strip keeps the keyboard; a press elsewhere takes it. With
// "keys": false the strip never has it: a prompt or a shell holds it.
#pragma once

#include "element.h"

#include <memory>

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_tab_strip();

}  // namespace nexus::app::window_prax
