// A card: the one box every modal of the window is (v1.0.80 src/view.cpp modalLayer, modalCard, selectorModalCard,
// modalOutline, centreOverWholeWindow), centred across and down the whole window, the tab strip included.
//
//   modal     whether it takes all input: a press outside it says {"kind": "card_outside", "card": key}, and no pointer or
//             wheel goes past it. One that is not lets the pointer through beside it (v1's Disconnected card: the tab
//             strip still works), save over its `dim`: what is shaded takes nothing
//   pressable a press on it says {"kind": "card_pressed", "card": key} (the lock card)
//   width     px, and max_width; margin, what the window keeps free each side                       px
//   padding_x, padding_y, gap; fill (#rrggbb[aa]), radius
//   extend_x, extend_y    its face, the fill and the ring, reaches past its own box by these percents of the box's width
//             and height, each side (v1's SelectorBackground: a card of rows)
//   max_height    px, of its own box
//   clear_top     px: a press above this is not the card's, though it is modal (the tab strip over a picker)
//   dim       {"color": #rrggbbaa, "top": px}: what is under it, from `top` down
//   outline   {"width", "ink" (#rrggbb), "still", "curve" [[time, place], ...], "motion" ("ease", "linear"), "seconds",
//             "floor", "dim" (its light at its dimmest, a part of `ink`'s), "peak" (at its brightest, on a display with
//             headroom)}: a ring inside its edge, breathing as the prompt's caret does and slower; `still` holds it lit
//   children  what it holds, in a column, stretched across
#pragma once

#include "element.h"

#include <memory>

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_card();

// The field a secret is typed in: one long pill, masked, its dots centred (v1.0.80 src/view.cpp askPill). Its value is
// the engine's secret dialog's alone (engine::WindowFacts secret_text, WindowEdits set_secret): it is in no field here,
// no event and no state. It takes the keyboard while it shows.
//
//   height, fill, border {"width", "color"}, margin_top     px, #rrggbb
std::unique_ptr<Element> make_secret_field();

// A stored value, masked, and shown only while a press holds it: the same fields as secret_field. The value is the engine's
// (engine::WindowFacts vault_text) and in no field, event or name here.
std::unique_ptr<Element> make_secret_held();

}  // namespace nexus::app::window_prax
