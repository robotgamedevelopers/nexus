// The PATH nexus and what it starts have, whatever opened it. v1's server had one written into its launchd file from the
// shell that set it up (v1.0.80 src/server/supervision.cpp launchdPlist); an app opened from Finder, or by launchd, is
// given macOS's bare one, on which neither nova-config (each AI's definition) nor a Homebrew program is found.
#pragma once

#include <string>
#include <string_view>

namespace nexus::app::engine {

// `given`, with the three places the person's own programs are in: before it when it is macOS's bare PATH or empty, as in
// v1's file; else, where a terminal has chosen an order, those it lacks after it. No shell is run for it: a startup file
// that waits would hold the window.
inline std::string server_path(std::string_view given, std::string_view home) {
    constexpr std::string_view kBare = "/usr/bin:/bin:/usr/sbin:/sbin";
    const bool bare = given.empty() || given == kBare;
    std::string out(bare ? std::string_view{} : given);
    const auto add = [&out](const std::string& dir) {
        if ((":" + out + ":").find(":" + dir + ":") != std::string::npos) return;
        if (!out.empty()) out += ':';
        out += dir;
    };
    if (!home.empty() && home.front() == '/' && home.find(':') == std::string_view::npos)
        add(std::string(home) + "/.local/bin");
    add("/opt/homebrew/bin");
    add("/usr/local/bin");
    if (bare) out += ":" + std::string(kBare);
    return out;
}

}  // namespace nexus::app::engine
