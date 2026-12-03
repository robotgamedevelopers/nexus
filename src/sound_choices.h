// Which conversations are quiet: the person's /quiet and /loud (View::setQuiet), kept per conversation of a server, and
// the default for a conversation with no choice of its own. Pure: no file, no OS, no Prax, so its unit test
// (tests/window/test_sound_choices.cpp) drives it; UiSounds (src/ui_sounds.h) reads and writes its files.
//
// A conversation's key is the server's name, a space, and the session's sound scope (FrameHost::soundScope: the session's
// id, AI and account, or "local <tab>" without a link). An empty scope (no AI conversation selected) has no key: it
// plays at the default, and a /quiet there is refused.
//
// The files, in the client's home: quiet.txt, "on\n" when the default is quiet; session-quiet.txt, one row per
// conversation whose choice differs from the default, its key quoted (std::quoted) and then 0 or 1.
#pragma once

#include <map>
#include <string>

namespace nexus {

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

} // namespace nexus
