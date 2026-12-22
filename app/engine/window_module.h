// The window role's own module (roadmap row 4.3): application_window, which holds the Prax window and its libraries.
// Only the window role loads it (engine/engine_entry.cpp nexus_app_run_window), so the server role, which loads the same
// application module, never maps Prax, Prax's code or the libraries it needs (fontconfig on Linux).
//
// The module sits beside the application module, which core loaded and checked. Its SHA-256 is compiled into the
// application module when both are built (window_module_sha256.h), and this loader refuses a module whose bytes do not
// hash to it, so the chain of trust core checked extends to it.
#pragma once

#include "app/engine/window_painter.h"

#include <memory>
#include <string>

namespace nexus::app::engine {

// The painter of the window module at `path`, whose SHA-256 must be `sha256_hex`; null with the reason in `error` if the
// file is missing, unreadable, does not hash to it, does not load, or exports no painter.
std::shared_ptr<WindowPainter> load_window_module(const std::string& path, const std::string& sha256_hex,
                                                  std::string& error);

}  // namespace nexus::app::engine
