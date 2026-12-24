#include "app/engine/window_state.h"

#include "app/starlark/json_lite.h"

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
    std::string out = std::string(size) + platform + "\",\"version\":" + nexus::starlark::detail::json_escape(in.version) +
                      ",\"text_steps\":" + std::to_string(in.text_steps);
    if (in.notch) {
        char notch[160];
        std::snprintf(notch, sizeof notch, ",\"notch\":{\"left\":%.3f,\"top\":%.3f,\"right\":%.3f,\"bottom\":%.3f}",
                      static_cast<double>(in.notch->left), static_cast<double>(in.notch->top),
                      static_cast<double>(in.notch->right), static_cast<double>(in.notch->bottom));
        out += notch;
    }
    return out + "}";
}

}  // namespace nexus::app::engine::window_sections
