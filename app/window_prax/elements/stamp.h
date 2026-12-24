// `stamp`: an image that goes with the next message, small, in the row above the prompt: the picture alone, filling a
// square whose corners it is cut to; a glyph in a thin frame while it is decoded, and another when it cannot be.
//
// Carried from v1.0.80 src/view.cpp attachmentStrip (:1773-1872), one of its stamps. The row, how many show and the words
// beside them are the game's (scripts/views/window_prompt.star tray). A press on one does nothing.
//
//   {"kind": "stamp", "key", "session": "7", "index": 0, "size", "radius", "fill", "outline_ink", "outline_width"}
//
// The image's bytes are the draft's own (WindowFacts::draft_image); they are decoded off the frame's thread.
#pragma once

#include "element.h"

#include <memory>

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_stamp();

}  // namespace nexus::app::window_prax
