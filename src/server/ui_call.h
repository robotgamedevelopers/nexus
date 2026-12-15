// nexus_ui (docs/ui-configuration.md, "Changing the UI by talking to an AI"): an AI changes how the person's window
// looks by talking with them, and the change is live at the window's next frame (Glenn, 2026-11-30: "We need to be
// able to customize just by talking to AIs, and this customization goes live right away."; 2026-12-05: "Configuration
// is not done by UI, or by slash commands, but by talking with your AI."). The driver sends the call as a `house` line
// with action "ui"; the server answers it here, on the layer of the window on its own machine (the client home beside
// the server's, ~/.nexus/client), through the same library the window reads it with (ui_layer.h uiLayerCall): checked
// by the window's own validator before it is written, logged with who asked, which AI and when, and undoable. A locked
// rule (AGENTS.md) is readable and refused with the rule named.

#pragma once

#include <functional>
#include <string>

#include "driver/protocol.h"

namespace nexus::server {

// The layer call (ui_layer.h uiLayerCall): the client home and one JSON request, answered with JSON.
using UiLayer = std::function<std::string(const std::string& dir, const std::string& request)>;

// Where the call lands: the client home of this machine and the machine's name, said in every answer so the AI can tell
// the person which window changed.
struct UiPlace {
    std::string dir;
    std::string host;
};

// One nexus_ui call from AI `ai` (the server says which AI; the call cannot name another), at UTC time `time`
// (2026-12-05T12:00:00Z). The verbs are the layer's own: show [key], history, set key value, unset key, undo; a change
// needs `who`, the person who asked. Answered with the layer's answer as the receipt, or why it was refused as the
// error. `layer` empty: this program has no window, so there is no layer here, and the call is refused saying so.
driver::BusResult uiCall(const UiLayer& layer, const UiPlace& place, const std::string& ai, const driver::House& h,
                         const std::string& time);

} // namespace nexus::server
