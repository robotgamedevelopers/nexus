// The menu that drops from the selected tab: its live sessions, one row each, joined with the tab as one shape. Carried
// from v1.0.80 src/view.cpp (sessionDropMenu, joinedPanel, placeRow, routeSessionMenu); the gesture and whose menu shows
// are app/window/drop_menu.h.
//
// The node is in the tree at all times, after the tabs it drops from: it opens on the press itself, with the rows it was
// last given, and draws nothing while it is closed.
//
//   tab                    the selected tab's id; its menu is the one offered
//   anchor, anchor_label   the keys of the tab's node and of its label's: the menu drops from the first, and its rows' text
//                          starts where the second's does
//   rows                   [{"id", "label", "light" (a colour, none for no light), "shown" (it has the mark)}]
//   click_rows             a click on the tab opens it with at least this many rows; the keys do with one
//   blocked                a card is over the window: no menu opens, and an open one goes
//   believed_open          the window's state has it open: one that is closed says so again; no longer: one that was open closes
//   wrap, repeats          the light goes round the ends; a held key keeps stepping
//   tab_move_threshold (px), tab_move_bias    a press past the first, and that much more sideways than down, is the
//                          tab's move
//   keys                   lists of chords (window_config.star normal_chord): "open_previous", "open_next" open it, or
//                          step an open one; "previous", "next", "confirm", "dismiss" are the open menu's; "carry" select a
//                          tab and take the menu along; "pass" close it and go on. An open menu takes every other key that has a chord
//   fill, radius, gap, row_height, padding_x, em, max_width_em    its look; em is the tab label's size
//   light_em, light_gap_em the light, and the space after it, in em
//   hover_fill, hover_opacity    the lit row
//   label                  the rows' text (label.h), without its words
//   mark, mark_ink         what stands at the end of the shown row
//   join, join_radius, anchor_radius    one shape with the tab, its fillets, and the tab's corners
//
// It says: {"kind": "menu_opened", "menu": its key, "tab", "by": "click" | "keys" | "tab"}, menu_moved (the light),
// menu_picked ("row": its id), and menu_closed ("by": "pick" (the one lit, or none) | "escape" | "dismiss" | "outside" | "move" | "pass" | "gone"; with
// "pass", the "chord" and the lit "row").
#pragma once

#include "element.h"

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_drop_menu();

}  // namespace nexus::app::window_prax
