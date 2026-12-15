// Setup and the portal must agree about which desktop owns Alt-grave.
#pragma once

#include <string>

namespace nexus {

enum class HotkeyDesktop { Unset, Other, Gnome, Kde, Sway, Hyprland, River, Labwc };

// Prefer an explicit XDG_CURRENT_DESKTOP. Without one, a compositor session marker
// keeps setup from taking GNOME's keys simply because gsettings is installed.
inline const char* hotkeySession(const char* current, const char* hyprland, const char* sway) {
    if (current && *current) return current;
    if (hyprland && *hyprland) return "Hyprland";
    if (sway && *sway) return "sway";
    return "";
}

// Take the first supported whole name, skipping distribution prefixes like ubuntu.
inline HotkeyDesktop hotkeyDesktop(std::string list) {
    if (list.empty()) return HotkeyDesktop::Unset;
    for (char& c : list)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    for (std::size_t at = 0; ; ) {
        const auto end = list.find(':', at);
        const auto name = list.substr(at, end - at);
        if (name == "gnome" || name == "gnome-classic" || name == "gnome-flashback") return HotkeyDesktop::Gnome;
        if (name == "kde") return HotkeyDesktop::Kde;
        if (name == "sway") return HotkeyDesktop::Sway;
        if (name == "hyprland") return HotkeyDesktop::Hyprland;
        if (name == "river") return HotkeyDesktop::River;
        if (name == "labwc") return HotkeyDesktop::Labwc;
        if (end == std::string::npos) return HotkeyDesktop::Other;
        at = end + 1;
    }
}

} // namespace nexus
