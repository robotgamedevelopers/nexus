// Nexus's own directories under a home directory: each server's state, and beside each the folder of its vault's wrapping
// key. policy/wall_floor.txt is the one list (its entries that begin with ".nexus"); this is how v2's checks ask it.
// Header only, for the broker, the engine, the jobs and the migration too.
#pragma once

#include "nexus_dirs_gen.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::wall {

// The wrapping key's folder of a state directory is named after it (app/vault wrap.h).
inline constexpr std::string_view kWrapSuffix = "-vault-wrap";

inline bool is_wrap_dir_name(std::string_view name) {
    return name.size() >= kWrapSuffix.size() && name.substr(name.size() - kWrapSuffix.size()) == kWrapSuffix;
}

// Whether one component of a path is the name of one of them. In one case: ~/.Nexus is ~/.nexus on macOS.
inline bool is_nexus_dir_name(std::string_view component) {
    return std::any_of(std::begin(kNexusDirs), std::end(kNexusDirs), [&](std::string_view name) {
        return name.size() == component.size() && std::equal(name.begin(), name.end(), component.begin(), [](char a, char b) {
            return a == (b >= 'A' && b <= 'Z' ? static_cast<char>(b - 'A' + 'a') : b);
        });
    });
}

// Each of them under `home`, and the running server's own state directory with the folder beside it, wherever that is.
// Either may be empty.
inline std::vector<std::string> nexus_dirs(std::string home, std::string state_dir) {
    std::vector<std::string> out;
    const auto trim = [](std::string& s) {
        while (s.size() > 1 && s.back() == '/') s.pop_back();
    };
    trim(home);
    trim(state_dir);
    if (!home.empty() && home != "/") {
        for (const std::string_view name : kNexusDirs) out.push_back(home + "/" + std::string(name));
    }
    if (!state_dir.empty() && state_dir != "/") {
        for (const std::string& dir : {state_dir, state_dir + std::string(kWrapSuffix)}) {
            if (std::find(out.begin(), out.end(), dir) == out.end()) out.push_back(dir);
        }
    }
    return out;
}

}  // namespace nexus::app::wall
