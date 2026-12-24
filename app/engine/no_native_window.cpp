// The application opens no window of its own: core does (docs/design/nexus-2.md). Its module still holds the portable
// presenter, for the engine's headless checks, and this keeps core's native window out of it, so that a process with
// both (Nexus.app and its children) has each of the window's Objective-C classes once.
#include "core/window/internal.h"

namespace nexus::core::window {

std::unique_ptr<BackendHost> make_backend_host() { return make_headless_backend_host(); }

}  // namespace nexus::core::window
