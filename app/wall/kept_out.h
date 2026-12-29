// Whether ais.json's limit_keeps_out contradicts an AI's own directories: an entry that is one of them, or holds one, is a
// mistake in the configuration, and the AI does not start (Glenn, 2026-12-29). Asked by every way a program of an AI's is
// started, before it is. Header only, for the drivers and the engine.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::wall {

// What a directory is to the AI ("project directory"), and where it is.
using OwnDirectory = std::pair<std::string_view, std::string>;

inline std::string kept_out_form(const std::string& path, bool real) {
    std::error_code ec;
    const std::filesystem::path given(path);
    std::string out = (real ? std::filesystem::weakly_canonical(given, ec) : given.lexically_normal()).generic_string();
    if (ec || out.empty()) out = given.lexically_normal().generic_string();
    while (out.size() > 1 && out.back() == '/') out.pop_back();
#if defined(__APPLE__)
    for (char& c : out) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;  // one place in any case
#endif
    return out;
}

// The line for the AI's tab, naming the entry and the directory; empty when nothing contradicts. Each is compared as it is
// written and as it is on disk.
inline std::string kept_out_refusal(const std::vector<std::string>& kept_out, const std::vector<OwnDirectory>& own) {
    for (const std::string& entry : kept_out) {
        if (entry.empty()) continue;
        for (const auto& [what, dir] : own) {
            if (dir.empty()) continue;
            for (const bool real : {false, true}) {
                const std::string place = kept_out_form(entry, real), mine = kept_out_form(dir, real);
                const bool is = mine == place;
                if (!is && !(mine.size() > place.size() && mine.compare(0, place.size(), place) == 0 &&
                             (place == "/" || mine[place.size()] == '/'))) {
                    continue;
                }
                return "The AI does not start: limit_keeps_out in ais.json names " + entry + ", which " +
                       (is ? "is" : "holds") + " the AI's " + std::string(what) + (is ? "" : ", " + dir) +
                       ". Change one of the two.";
            }
        }
    }
    return {};
}

}  // namespace nexus::app::wall
