// What v2 sync carries that the window's views read, as the JSON the game's views take (scripts/views/window_tabs.star
// tab_view's `state`). The engine's half: it reads the replica's records and passes them on in their order, deciding
// nothing about how they are shown.
//
// Today: the AIs from the `roster` kind (`primary:<ai>` to the AI's primary session id). What v2 sync adds for the
// window (row t-sp-window-data: per-session harness, model, account, usage, child pips, tool rows) is read here, one
// field at a time, as it lands.
#pragma once

#include "store.h"

#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::window_prax {

// {"ais": [{"name": <ai>, "session": <primary session id>}, ...], "selected": <ai>} from the `roster` records, in the
// records' order. A record that is not a primary, or whose session id does not parse, is left out.
std::string tab_state_json(const std::vector<store::Record>& roster, std::string_view selected_ai);

}  // namespace nexus::app::window_prax
