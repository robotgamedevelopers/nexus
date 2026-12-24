// A key press as the game reads it (piece G of the window port, land/window/PORT.md): the platform's codes made v1's
// chord names. Which chord does what is the game's (scripts/views/window.star event).
#pragma once

#include "core/interface/interface.h"

#include <string>

namespace nexus::app::engine {

// The chord a key press is, as v1 names it: its modifiers in the order Control, Alt, Shift, Command, then the key
// ("Shift+Command+ArrowLeft"). Empty for a key that has no name here.
std::string window_key_chord(const core::interface::Input& input);

// {"kind": "key", "chord", "repeat"}: a held key's repeats are marked, for the game to leave alone.
std::string window_key_event_json(const core::interface::Input& input);

}  // namespace nexus::app::engine
