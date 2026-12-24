// Carried from v1.0.80 src/sound_choices.h.
// Which conversations are quiet: the person's /quiet and /loud, kept per conversation of a server, and the default for a
// conversation with no choice of its own. Pure: no file, no OS, so its unit test (tests/choices_test.cpp) drives it;
// the window's WindowSounds (app/engine/window_sounds.h) reads and writes its files.
//
// A conversation's key is the server's name, a space, and the session's sound scope (its id, AI and account). An empty
// scope (no AI conversation selected) has no key: it plays at the default, and a /quiet there is refused.
//
// The files, in the client's home: quiet.txt, "on\n" when the default is quiet; session-quiet.txt, one row per
// conversation whose choice differs from the default, its key quoted (std::quoted) and then 0 or 1.
#pragma once

#include <map>
#include <string>

namespace nexus::app::window_audio {

class SoundChoices {
public:
    // What quiet.txt and session-quiet.txt hold (either empty when the file is not there).
    void load(const std::string& defaultText, const std::string& sessionsText);
    // The key of `scope` on `server`; empty for an empty scope.
    static std::string key(const std::string& server, const std::string& scope);
    bool quiet(const std::string& key) const;
    // The person's choice for `key` (not empty), and the text session-quiet.txt then holds.
    std::string choose(const std::string& key, bool quiet);
    bool defaultQuiet() const { return defaultQuiet_; }
private:
    bool defaultQuiet_ = false;
    std::map<std::string, bool> sessions_;
};

}  // namespace nexus::app::window_audio
