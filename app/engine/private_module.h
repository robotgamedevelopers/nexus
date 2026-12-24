// Loads a module of nexus's own from bytes in memory that the caller has checked (their SHA-256, or because they came
// inside the signed application module): the window's (window_module.h) and the server terminals' emulator
// (app/terminals/vterm/vterm_module.h). What is loaded is a private copy of those bytes, never a path another program could change: on
// Linux a sealed memfd (no write, no grow, no shrink, no further seal), elsewhere a file readable by its owner alone
// (0600) in a directory of its own (0700) that is made, loaded and removed here.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace nexus::app::engine {

// dlopen's handle, for the process's life; null with the reason in `error`. `what` names the module in the reason
// ("window"). `before_load`, a test's, is called with the copy's descriptor and path just before it is loaded.
[[nodiscard]] void* load_private_module(const std::uint8_t* data, std::size_t size, const std::string& what,
                                        std::string& error,
                                        const std::function<void(int fd, const std::string& path)>& before_load = {});

}  // namespace nexus::app::engine
