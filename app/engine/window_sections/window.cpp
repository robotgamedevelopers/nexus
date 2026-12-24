#include "app/engine/window_state.h"

#include <cstdio>

namespace nexus::app::engine::window_sections {

std::string window(const WindowStateInput& in) {
#if defined(__APPLE__)
    const char* platform = "macos";
#elif defined(_WIN32)
    const char* platform = "windows";
#else
    const char* platform = "linux";
#endif
    char size[96];
    std::snprintf(size, sizeof size, "{\"width\":%.3f,\"height\":%.3f,\"platform\":\"", static_cast<double>(in.width),
                  static_cast<double>(in.height));
    return std::string(size) + platform + "\",\"version\":\"" NEXUS_WINDOW_VERSION "\"}";
}

}  // namespace nexus::app::engine::window_sections
