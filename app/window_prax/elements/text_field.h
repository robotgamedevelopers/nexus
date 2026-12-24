// {"kind": "text_field", "key", "text", "placeholder", "focus", ...place}: one line of text the person edits, the kit's
// own field. It says {"kind": "text_changed", "key", "text"} at each edit. `text` is what the game would have it hold:
// it replaces what the person typed only when the game changes it. `focus` is a number: when it moves, the field takes
// the keyboard with all its text selected. Keys go to the game's bindings first (Enter, Escape), then to the field.
#pragma once

#include "element.h"

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_text_field();

}  // namespace nexus::app::window_prax
