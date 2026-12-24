// The window role's own module (roadmap row 4.3): application_window, which holds the Prax window and its libraries.
// Only the window role loads it (engine/engine_entry.cpp nexus_app_run_window), so the server role, which loads the same
// application module, never maps Prax, Prax's code or the libraries it needs (fontconfig on Linux).
//
// The module sits beside the application module: in an install, in apps/<build id>/, where core placed both from its
// signed package (core/supervisor/store.cpp: the package's window payload, listed in manifest.bin and covered by the
// build id and the signature); in a build or Nexus.app, beside it on disk. Its SHA-256 is compiled into the application
// module when both are built (window_module_sha256.h), and this loader refuses a module whose bytes do not hash to it, so
// the chain of trust core checked extends to it.
//
// The bytes loaded are meant to be the bytes hashed. The file is opened without following a symbolic link and read once; those bytes
// are hashed, and what is loaded is a private copy of them, never the path again: on Linux a sealed memfd (no write, no
// grow, no shrink, no further seal), elsewhere a file readable by its owner alone (0600) in a directory of its own
// (0700) that this loader makes, loads and removes. So only Linux closes the gap whole: elsewhere a program of the same
// login could still rewrite that file between its writing and its load. macOS checks no code signature of its own here: the programs are
// signed without the hardened runtime (core/cmake/macos_signing.cmake nexus_core_sign_program: no --options runtime),
// so library validation is off, and the SHA-256 is the check.
#pragma once

#include "app/engine/window_painter.h"

#include <functional>
#include <memory>
#include <string>

namespace nexus::app::engine {

// Points a test can watch or act at; none is set in production.
struct WindowModuleLoadHooks {
    // Called once the module's bytes are read and hash to the build's, before they are copied and loaded.
    std::function<void()> after_hash;
    // Called with the descriptor of the private copy (and its path) that is about to be loaded.
    std::function<void(int fd, const std::string& path)> before_load;
};

// The painter of the window module at `path`, whose SHA-256 must be `sha256_hex`; null with the reason in `error` if the
// file is missing, a symbolic link, unreadable, does not hash to it, cannot be copied, does not load, or exports no
// painter.
std::shared_ptr<WindowPainter> load_window_module(const std::string& path, const std::string& sha256_hex,
                                                  std::string& error, const WindowModuleLoadHooks* hooks = nullptr);

}  // namespace nexus::app::engine
