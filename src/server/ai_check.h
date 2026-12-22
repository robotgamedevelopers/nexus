// A check of every AI's driver run outside the server's loop, in the process that asks: `nexus-server check-ais` with
// no server or --here, a harness update's canary, and install's canary (docs/builds.md, "The canary"). The caller
// (server.cpp checkWith) reads the config, the accounts and the drivers file; this builds each AI's subject
// (server/ai_health.h), starts each driver with --check and judges what it says.
//
// Which verified Claude helper the drivers of a verified account are given is decided here, by the build whose
// drivers are started, and only by it: the program's own build gives its own helper, held to the digest compiled into
// the program (the caller's Helper); a placed build checked by install's canary gives its own helper, held to its own
// manifest (canaryOfBuild, builds::helperOfPlacedBuild), whichever program runs the install. A helper refused is
// said on each verified Claude AI (Subject::helperRefused), which is then not ready: never checked without its
// verified login (the studio, 2026-12-08).

#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "server/ai_health.h"
#include "server/home.h"
#include "server/install.h"

namespace nexus::server::health {

// What a check reads, as the caller read it: the files as they are now.
struct CheckFiles {
    const accounts::Registry* registry = nullptr;
    std::string serverDir;          // <dir>: its builds/ hold the builds a canary checks
    std::string home;               // $HOME
    std::string driversPath;        // <dir>/drivers, for the fixes
    std::string drivers;            // the drivers file's text
    std::set<std::string> signedIn; // the accounts signed in (accountSignedIn)
    std::string machine;            // serverMachine
    std::string hostName;
    std::map<std::string, std::uint64_t> outUntil;  // the credits book's entries
    std::string authClaude;         // the Claude CLI a verified account's driver names with --auth-claude
};

// The verified Claude helper a check gives the drivers of a verified account: its path, or none and why it was
// refused (builds::helperOfBuild). Both empty: none was asked for (the check names no program).
struct Helper {
    std::string path;
    std::string refused;
};

// The helper of the program at `self`, held to `digest`, the one that program was built with. It is in the program's
// helpers' folder (server/home.h helperDirOf), which is not the program's own folder when it runs from inside an app
// (<build>/Nexus.app/Contents/MacOS/Nexus, its helpers in <build>/bin).
Helper helperOfProgram(const std::string& self, const std::string& digest);

// The rows of a check of every AI: each driver as `files.drivers` runs it, started with --check (and --check-provider
// when `deep`), unless `startNothing`; `self` the server program the check takes as the server's (before, judge);
// `helper` what its verified Claude drivers are given. Blocks until every driver has answered or reached its deadline.
// `look` how the files are looked at: realFiles() unless a functional test gives its own (one that takes its working
// directory for an ordinary place, whatever volume it is on).
std::vector<Row> runCheck(const CheckFiles& files, const std::string& self, const Helper& helper, bool startNothing,
                          bool deep, FileLook* look = nullptr);

// install's canary of the placed build `build` (server/install.h Canary): each driver line pinned to
// <dir>/builds/<build>/ (install::pinDriversToBuild), that build's program taken as the server's, and its own helper
// held to its own manifest (builds::helperOfPlacedBuild); never --check-provider. Each AI's readiness in *ais, a
// verified Claude AI whose build's helper was refused not ready, naming the helper and the manifest. False with why
// when it has no AIs to read (no registry); the caller refuses a config or drivers file that does not read first.
bool canaryOfBuild(const CheckFiles& files, const std::string& build, std::vector<install::AIReady>* ais,
                   std::string* why, FileLook* look = nullptr);

// Where a check reads, in the server directory (server.h Paths): the directory, $HOME, the drivers file and the logins.
struct CheckPlace {
    std::string dir;
    std::string home;
    std::string drivers;
    std::string accounts;
};

// What a check reads there, as the server would take it at its start: the accounts and AIs (nexus-config), each
// account's login, the credits book, this machine, and the Claude CLI (`settings`, the config the caller read; else on
// PATH); `drivers` the drivers file's text. False with why when the accounts and AIs do not read; `registry` holds
// what the result points at.
bool readCheckFiles(const CheckPlace& place, const ServerSettings& settings, const std::string& drivers,
                    accounts::Registry* registry, CheckFiles* out, std::string* why);

// install's canary as `nexus-server install` runs it (server.cpp canaryReadiness, a call into this): the drivers file
// at place.drivers (none: false, with why), readCheckFiles, then canaryOfBuild.
bool canaryAt(const CheckPlace& place, const ServerSettings& settings, const std::string& build,
              std::vector<install::AIReady>* ais, std::string* why, FileLook* look = nullptr);

} // namespace nexus::server::health
