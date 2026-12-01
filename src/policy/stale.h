#pragma once

#include <string>

namespace nexus::policy {

// An applied bundle runs in place of the rules this binary packages. When the bundle at `path` (a host's
// policy.bundle.json) is not what `nexus policy apply <side> policy/rules` writes from this build's commit, by content,
// this returns one line naming the file, how it differs, and the fix; it returns an empty string when the file is
// absent or the same. It warns; nothing refuses to start over it. Its own header, so a change here rebuilds only the
// few files that call it.
std::string staleBundle(const char* side, const std::string& path);
// What the window says at launch about its applied bundle (docs/policy.md, "Edit, preview and apply"). A bundle that
// differs from the rules this build packages is the person's customization, the point of nexus, never a fault: one
// plain line for the client log, and nothing for the transcript (Glenn saw the old WARNING in his transcript after a
// live policy edit, 2026-11-30). A bundle the window cannot use is said by the policy reader in the log, and the window
// keeps the packaged or the last good rules; the transcript stays clear unless the window cannot render.
struct LaunchNote {
    std::string log;          // for the client log, or empty
    std::string transcript;   // for the end of the transcript: empty
};
LaunchNote clientBundleNote(const std::string& path);
// The bundle `nexus policy apply <side> policy/rules` writes from this build's commit, as JSON (for the tests).
std::string packagedBundle(const char* side, std::string& why);

}  // namespace nexus::policy
