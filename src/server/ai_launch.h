// The OS side of running an AI as its own Unix user (server/ai_user.h, docs/ai-users.md): the launcher verb that runs
// as the AI user, the server's start of it through sudo with the launch channel, and the runtime the server publishes
// for it. POSIX.

#pragma once

#include <sys/types.h>

#include <string>
#include <vector>

#include "server/ai_user.h"

namespace nexus::server::aiuser {

// `nexus server ai-launch <user>`: run by sudo as user. Reads the launch on descriptor 4, refuses it whole unless
// specRefusals finds nothing and this process is user (uid and euid, never root); then seeds the login into the
// user's harness home, starts the driver (its own process group, standard input and output as given), forwards the
// signals sudo relays, ends the driver's whole tree when the driver ends or sudo is gone (a SIGKILL of the server's
// never reaches this user's processes: tests/server/ai_user_bench.cpp), sends a renewed login back, and exits as the
// driver did. Exit 126 when refused, with each reason on standard error.
int launchMain(int argc, char** argv);

// This program's own file, its real path (the binary a publish copies as bin/nexus).
std::string thisProgram();

// The person running this process (getpwuid(getuid())), and their primary group's name.
std::string personName();
std::string personGroup();

// Publish the runtime (runtimeRoot): self as bin/nexus, and each unit under mirror/, owned by this user, readable
// (never writable) by the group nexus-ai, nothing for others. A unit is copied again only when its directory's real
// path, inode or modification time changed (force: always). On macOS a copy is a clone (cp -c), on Linux a reflink
// where the file system has them. False, with why, when the root is not this user's own directory (a squatter), the
// group is missing, or a copy fails; did: what was copied.
bool publish(const std::string& root, const std::string& self, const std::vector<std::string>& units, bool force,
             std::string* why, std::vector<std::string>* did = nullptr);

// Start spec's driver as spec.user: launchArgv through sudo, hold as descriptor 3 (when given), the launch channel as
// descriptor 4, standard input and output on pipes (ours non-blocking), standard error this process's. A thread of its
// own writes the spec on the channel and then takes each login the launcher sends back, writing it into storeHarness
// (the account's harness home in the server's store: ~/.nexus/server/harness/<provider>/<account>) 0600, atomically,
// and answering ok. Returns sudo's pid, or -1 with why.
pid_t spawnAsUser(const Spec& spec, const std::string& root, const std::string& storeHarness, int hold, int* in,
                  int* out, std::string* why);

// The server's end of a launch channel: writes spec, then takes each login sent back into storeHarness and answers;
// returns when the launcher's end closes, and closes fd. spawnAsUser runs it on a thread of its own.
void serveChannel(int fd, Spec spec, std::string storeHarness);

// The login files and receipt in an account's harness home, as a spec carries them (those that are there).
std::vector<LoginFile> readLogins(const std::string& provider, const std::string& storeHarness);

} // namespace nexus::server::aiuser
