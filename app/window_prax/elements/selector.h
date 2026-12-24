// The rows of a picker, one of them lit: the models, the efforts, an AI's archived sessions, its accounts. Carried from
// v1.0.80 src/view.cpp accountSelector; it stands in a card (card.h), whose face and outline are the card's.
//
//   headings        lines over the rows (label.h, each a label's own fields)
//   rows            [{"id", "text", "mark" (before the text), "selected"}]; the ids differ
//   visible_rows    more than these scroll: the first shown moves only as far as keeps the lit row in sight
//   row_height, heading_gap (over the first row), row_gap (over the others)      px
//   label           the rows' text (label.h), without its words; selected_label the lit row's
//   text_max        px: a row's text past it is cut, its mark kept whole
//   selected        the lit row's fill (pulse.h), or selected_fill with no motion; radius, its corners
//
// A press on a row says {"kind": "row_picked", "list": its key, "row": id}. Which row is lit is the game's.
#pragma once

#include "element.h"

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_selector();

}  // namespace nexus::app::window_prax
