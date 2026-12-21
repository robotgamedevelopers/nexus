// Setup and the portal must agree about which desktop owns Alt-grave.
#pragma once

#include <string>

namespace nexus::core::window {

enum class HotkeyDesktop { unset, other, gnome, kde, sway, hyprland, river, labwc };

// Prefer an explicit XDG_CURRENT_DESKTOP. Without one, a compositor session marker
// keeps setup from taking GNOME's keys simply because gsettings is installed.
inline const char* hotkey_session(const char* current, const char* hyprland, const char* sway) {
    if (current && *current) return current;
    if (hyprland && *hyprland) return "Hyprland";
    if (sway && *sway) return "sway";
    return "";
}

// Take the first supported whole name, skipping distribution prefixes like ubuntu.
inline HotkeyDesktop hotkey_desktop(std::string list) {
    if (list.empty()) return HotkeyDesktop::unset;
    for (char& c : list)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    for (std::size_t at = 0; ; ) {
        const auto end = list.find(':', at);
        const auto name = list.substr(at, end - at);
        if (name == "gnome" || name == "gnome-classic" || name == "gnome-flashback") return HotkeyDesktop::gnome;
        if (name == "kde") return HotkeyDesktop::kde;
        if (name == "sway") return HotkeyDesktop::sway;
        if (name == "hyprland") return HotkeyDesktop::hyprland;
        if (name == "river") return HotkeyDesktop::river;
        if (name == "labwc") return HotkeyDesktop::labwc;
        if (end == std::string::npos) return HotkeyDesktop::other;
        at = end + 1;
    }
}

enum class SetupHotkey { bind_gnome, bind_kde, print_step };

inline bool window_asks_portal(HotkeyDesktop desktop) {
    // Preserve the v1 unset-session fallback. Only setup knows whether gsettings answered.
    return desktop != HotkeyDesktop::gnome && desktop != HotkeyDesktop::kde;
}

inline bool window_asks_portal(const std::string& session) {
    return window_asks_portal(hotkey_desktop(session));
}

inline bool register_overlay_portal(bool native_display, bool overlay, bool global_hotkey,
                                    const char* current, const char* hyprland, const char* sway) {
    return native_display && overlay && global_hotkey &&
           window_asks_portal(hotkey_session(current, hyprland, sway));
}

// The portal delivers one activation per press. Two presses between polls cancel.
inline bool portal_toggles_visibility(unsigned presses) noexcept {
    return (presses & 1u) != 0;
}

inline SetupHotkey setup_hotkey(HotkeyDesktop desktop, bool gsettings_answers) {
    if (desktop == HotkeyDesktop::kde) return SetupHotkey::bind_kde;
    if ((desktop == HotkeyDesktop::unset || desktop == HotkeyDesktop::gnome) && gsettings_answers)
        return SetupHotkey::bind_gnome;
    return SetupHotkey::print_step;
}

inline std::string setup_hotkey_note(HotkeyDesktop desktop, const std::string& toggle) {
    // sway reads ~/.config/sway/config in place of its own /etc/sway/config, not as well: with no such file, the one
    // line made into one would be all of sway's config (no keys, no bar), so the step copies sway's own first.
    if (desktop == HotkeyDesktop::sway)
        return "hotkey: add `bindsym Mod1+grave exec " + toggle + "` to ~/.config/sway/config, then `swaymsg reload` (with no "
               "such file yet, first `mkdir -p ~/.config/sway && cp /etc/sway/config ~/.config/sway/config`: sway reads "
               "yours in place of its own)";
    if (desktop == HotkeyDesktop::hyprland)
        return "hotkey: add `bind = ALT, grave, exec, " + toggle + "` to ~/.config/hypr/hyprland.conf (Hyprland reloads it)";
    if (desktop == HotkeyDesktop::kde)
        return "hotkey: KWin's shortcut service did not answer, so nothing was bound: run setup again from a terminal in the "
               "Plasma session (it binds Alt-` there), or in System Settings, Keyboard, Shortcuts, take Alt-` from "
               "KWin's \"Walk Through Windows of Current Application\", then Add New, Command or Script: `" + toggle +
               "`, and give it Alt-` (the key left of 1)";
    if (desktop == HotkeyDesktop::river)
        return "hotkey: add `riverctl map normal Alt grave spawn '" + toggle + "'` to ~/.config/river/init";
    if (desktop == HotkeyDesktop::labwc)
        return "hotkey: add `<keybind key=\"A-grave\"><action name=\"Execute\" command=\"" + toggle +
               "\"/></keybind>` to the <keyboard> of ~/.config/labwc/rc.xml, then `labwc --reconfigure`";
    return "hotkey: bind Alt-` (the key left of 1) in your desktop's keyboard shortcuts to the command `" + toggle +
           "` (sway: `bindsym Mod1+grave exec " + toggle + "`; setup binds it on GNOME, not on this desktop)";
}

} // namespace nexus::core::window
