// nexus_ui (docs/ui-configuration.md). The server supplies the AI and time and
// forwards the request only to the window whose prompt opened this turn.
#pragma once

#include <functional>
#include <string>

#include "driver/protocol.h"

namespace nexus::server {

// Empty error on success. No server filesystem access is needed to frame a request or read its answer.
std::string uiRequest(const std::string& ai, const driver::House& h, const std::string& time, std::string* request);
driver::BusResult uiAnswer(const std::string& nonce, const std::string& where, const std::string& answer);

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
