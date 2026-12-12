// The window owns both validation and storage. The server passes only the request
// and the receipt. Never interpret the request as a path or as server settings.
#pragma once

#include "ui_layer.h"

namespace nexus {

// check/apply take a complete config {version:1, settings:{...}}. Apply requires
// who, ai and time. Export is for local use by the client template operations.
// The existing show, history, set, unset and undo calls share this same layer.
inline std::string clientConfigCall(const std::string& client_home, const std::string& request) {
    return uiLayerCall(client_home, request);
}

} // namespace nexus
