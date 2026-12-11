#pragma once

// One AI name, one directory, on every platform. An AI's name becomes a directory name (<state_dir>/work/<ai>, the
// vault and memory places), so a name Windows would alter or alias is refused everywhere, not only on Windows: the
// same name must mean the same directory wherever the state dir lives. Shared by the bus (valid_ai_name), the broker
// (valid_ai_token) and the drivers' wall spec (is_valid_ai_name); each keeps its own character set and adds this.

#include <cstddef>
#include <string_view>

namespace nexus::app::ai_name {

inline char ascii_upper(char c) noexcept { return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c; }

inline bool ascii_iequal(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (ascii_upper(a[i]) != ascii_upper(b[i])) return false;
    }
    return true;
}

// True when `stem` (the name up to its first '.') is a Win32 reserved device name: CON, PRN, AUX, NUL, COM0-9 or
// LPT0-9, in any case. Win32 maps these to devices with or without an extension ("nul", "NUL.txt", "com1.tar.gz").
// COM0 and LPT0 are in Microsoft's current reserved list too.
inline bool is_windows_device_stem(std::string_view stem) noexcept {
    for (const char* dev : {"CON", "PRN", "AUX", "NUL"}) {
        if (ascii_iequal(stem, dev)) return true;
    }
    if (stem.size() == 4 && stem[3] >= '0' && stem[3] <= '9' &&
        (ascii_iequal(stem.substr(0, 3), "COM") || ascii_iequal(stem.substr(0, 3), "LPT"))) {
        return true;
    }
    return false;
}

// Why Windows would alter or alias `name` as a path component, or nullptr when it would not:
//   - a trailing '.' or ' ' (Win32 strips them: "emma." opens "emma");
//   - a reserved device name, with or without an extension;
//   - a '~' anywhere (an 8.3 short name such as "EMMA~1" can alias another entry).
inline const char* windows_alias_reason(std::string_view name) noexcept {
    if (!name.empty() && (name.back() == '.' || name.back() == ' ')) {
        return "AI name cannot end in '.' or ' ' (Windows strips them, so it would alias another name)";
    }
    if (name.find('~') != std::string_view::npos) {
        return "AI name cannot contain '~' (Windows 8.3 short names use it, so it could alias another name)";
    }
    const std::size_t dot = name.find('.');
    if (is_windows_device_stem(name.substr(0, dot))) {
        return "AI name cannot be a Windows device name (CON, PRN, AUX, NUL, COM0-9, LPT0-9), with or without an "
               "extension";
    }
    return nullptr;
}

}  // namespace nexus::app::ai_name
