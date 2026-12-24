// One home (docs/one-home.md): every AI lives in <home_root>/<name> on this machine's own disk, its own repository
// checked out there, its memory (working-memory/) and its cairns (cairns/) inside it, the checkouts of the projects it
// works on beneath work/, and its nexus work directory that home. The places it lived before are its "old homes",
// which a limited AI reads and never writes while it moves its own things across, and which it lets go of itself.
//
// `nexus-server home` makes a home and points the AI's configuration at it: plan (a dry run: what it would do,
// changing nothing), make, moved (an old home let go of), and show. Nothing of the AI's is moved, copied or deleted:
// the old homes stay where they are, untouched. The configuration is written to ais.json's working file, and
// `nexus-server config reload` applies it (a reload is explicit, as for any edit), committed with who asked.

#pragma once

#include <functional>
#include <string>
#include <vector>

#include "accounts/registry.h"

namespace nexus::server {

struct Paths;

// The folders a home holds, under its root: the AI's memory, its Cairn store, and the checkouts it works on.
inline const char* const kHomeMemory = "working-memory";
inline const char* const kHomeCairns = "cairns";
inline const char* const kHomeWork = "work";

// The old homes the AI name may read now: home.h oldHomesGranted with the text of kOldHomesDone in its home (at most
// 64 KiB of it), and of those only the ones that are directories now: a driver refuses a read directory that is not
// there, and an old home on a volume not mounted must not stop the AI. Each one left out goes to missing, when given,
// with why. Reads the file system.
std::vector<std::string> oldHomesReadable(const std::string& home, const accounts::Registry* registry,
                                          const std::string& name, std::vector<std::string>* missing = nullptr);

// The first 64 KiB of a file, or empty when it cannot be read.
std::string readSmallFile(const std::string& path);

// What planHome looks at on the disk: a seam for the unit tests.
struct HomeLook {
    std::function<bool(const std::string&)> exists;         // anything there (a link not followed)
    std::function<bool(const std::string&)> isDirectory;    // a directory, links followed
    std::function<bool(const std::string&)> isEmpty;        // a directory with nothing in it
    std::function<bool(const std::string&)> isCheckout;     // a directory holding .git
    std::function<std::string(const std::string&)> resolved;  // its real path, or the path when it cannot say
    // Whether the path (or, when it is not there, its nearest existing parent) is on the same volume as HOME.
    std::function<bool(const std::string&)> onHomeVolume;
};
HomeLook realHomeLook(const std::string& home);

// A home to make: what make does, in order, and the registry it writes.
struct HomePlan {
    std::string ai;
    std::string root;                    // aiHomeRoot
    std::string home;                    // <root>/<ai>
    std::string clone;                   // the repository to clone into home, or empty
    std::vector<std::string> makeDirs;   // made, each 0700, in order (missing ones only)
    std::string exclude;                 // the line added to home/.git/info/exclude (work/ stays out of the AI's repo)
    accounts::Registry after;            // the registry with the AI pointed at its home
    std::vector<std::string> changes;    // accounts::changes(before, after)
    std::vector<std::string> steps;      // every step, in plain words, as plan prints them
    std::vector<std::string> refusals;   // why it cannot be made; empty: it can
};

// The plan for the AI ai's home with HOME home on the machine named machine (the instance on this machine is the one
// pointed at the home; with none here, one named after the machine is added first in its list). repo: a repository to
// clone into an empty home (empty: none; the home is made empty, or kept as it is when it is there). olds: more old
// homes to grant beside the ones the plan finds itself (the instance's directory and the memory it had before, when
// those are not inside the home). Refused: an AI not in the registry, a root that homeRootRefusal refuses or not on
// HOME's volume (a harness working there would need a macOS privacy grant), a home that is there and is not a
// directory, a repo to clone into a home that is not empty, an old home that is not absolute or is inside the home,
// and any problem accounts::problems finds in the registry after. Pure, through look.
HomePlan planHome(const accounts::Registry& before, const std::string& home, const std::string& machine,
                  const std::string& ai, const std::string& repo, const std::vector<std::string>& olds,
                  const HomeLook& look);

// The registry with old an old home of ai no more (accounts::problems still holds); false, with why, when ai is not
// there or old is not one of its old homes.
bool dropOldHome(accounts::Registry* registry, const std::string& ai, const std::string& old, std::string* why);

// What `nexus-server home show` prints for every AI, or for ai only when given: the root, each AI's home, its work
// directory on this machine, its memory, its cairns and its old homes (each still granted, or said done).
std::vector<std::string> showHomes(const accounts::Registry& registry, const std::string& home,
                                   const std::string& machine, const std::string& ai,
                                   const std::function<std::string(const std::string&)>& doneText);

// Adds line (one line, no line break) to home/.git/info/exclude, after what is there, unless it is there already.
// The AI can write its own .git, so nothing on that path is followed: home, home/.git and .git/info are opened as
// directories with O_NOFOLLOW (info is made, 0755, when missing), the exclude file with O_NOFOLLOW, each refused when
// it is a link, not what it should be, or not owned by this process's user, and the exclude file when it has a second
// hard link (st_nlink != 1: a hard link to another file of this user's, whose bytes would be copied in). The new text goes to a fresh file in .git/info and
// is renamed over the exclude file, so a link put there between the read and the write is replaced, never written
// through. True when the line is there after (or home has no .git, a home that is not a checkout); false, with why,
// when refused or failed, having written nothing outside .git/info.
bool addExcludeLine(const std::string& home, const std::string& line, std::string* why);

// nexus-server home plan|make <ai> [--repo <url>] [--old <dir>]... | moved <ai> <dir> | show [<ai>], on the machine
// named machine (the server's, serverMachine).
int homeCommand(const Paths& paths, const std::vector<std::string>& args, const std::string& machine);

} // namespace nexus::server
