// Carried from v1.0.80 src/sound_choices.cpp.
#include "app/window_audio/sound_choices.h"

#include <iomanip>
#include <sstream>

namespace nexus::app::window_audio {

void SoundChoices::load(const std::string& defaultText, const std::string& sessionsText) {
    defaultQuiet_ = defaultText == "on\n";
    sessions_.clear();
    std::istringstream rows(sessionsText);
    std::string key;
    bool quiet;
    while (rows >> std::quoted(key) >> quiet) sessions_[key] = quiet;
}

std::string SoundChoices::key(const std::string& server, const std::string& scope) {
    return scope.empty() ? std::string{} : server + " " + scope;
}

bool SoundChoices::quiet(const std::string& key) const {
    const auto it = sessions_.find(key);
    return it == sessions_.end() ? defaultQuiet_ : it->second;
}

std::string SoundChoices::choose(const std::string& key, bool quiet) {
    if (quiet == defaultQuiet_) sessions_.erase(key);
    else sessions_[key] = quiet;
    std::ostringstream rows;
    for (const auto& [slot, value] : sessions_) rows << std::quoted(slot) << ' ' << value << '\n';
    return rows.str();
}

}  // namespace nexus::app::window_audio
