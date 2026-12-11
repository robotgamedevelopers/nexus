// nexus-server: the server the window talks to, on the machine that keeps going when the laptop is closed. It keeps
// the AI tabs (sync/hub.h) and each window's applied counter on disk (server/durable.h, src/store), so a restart,
// or a kill, loses nothing it acknowledged; and serves each window over a mosh session of its own
// (link/mosh_link.h), several at once.
//
// Like mosh-server, it is reached in two steps. `nexus-server new`, which the window runs over ssh, asks the running
// server for a session over a Unix socket in the person's own directory (mode 0600, in a directory of mode 0700),
// starting the server first if none runs; prints the session's line, `NEXUS CONNECT <port> <key>`; and exits. The
// server itself (`nexus-server serve`) runs on: one thread, one poll loop over the control socket and every session's
// UDP socket.
//
// A window that names itself (`new --client <id> --next <n>`: an id of 1 to 64 letters, digits, '-' or '_' it keeps
// across sessions, and the number of the first action it will send) has its applied counter kept in the store: when it
// reconnects, after a server restart or a lost session, and sends again the actions it has no acknowledgement for
// under their own numbers, the server skips those it applied before. A window that does not name itself gets a
// counter for that session only. A new session for a client ends that client's earlier session.
//
// A prompt sent to an AI's tab goes to the AI's driver, a child process the server starts and supervises
// (server/drivers.h, server/supervisor.h, docs/driver-protocol.md); the file `drivers` in the directory says which
// program each AI's driver is (server/driver_table.h).

#pragma once

#include <sys/types.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "server/swap_record.h"
#include "sync/formats.h"

namespace nexus::server {

namespace install {
struct AIReady;
}

struct Paths {
    std::string home;       // $HOME: an AI's ~ in the drivers file
    std::string top;        // $HOME/.nexus, which holds dir, made 0700 first; empty with --dir
    std::string dir;        // --dir, else $HOME/.nexus/server (server/home.h serverHome)
    std::string config;     // <dir>/config: the server's settings (config.h); it takes none yet
    std::string socket;     // <dir>/server.sock: the control socket
    std::string log;        // <dir>/server.log: a server `new` started writes here
    std::string store;      // <dir>/store: the sessions and the applied counters (src/store)
    std::string drivers;    // <dir>/drivers: which program is each AI's driver (server/driver_table.h)
    std::string accounts;   // $HOME/.nexus/server/accounts whatever --dir says: the logins, where the drivers read them
                            // (server/home.h accountsDir)
    std::string build;      // serve: the placed build this program runs from (server/builds.h holdBuild), learnt from
                            // its own resolved path; empty for a program outside one (a build tree)
    int buildHold = -1;     // serve: a close-on-exec descriptor of this program's hold on its build (BuildHold), for its
                            // drivers to inherit (Drivers::Options::buildHold); -1 outside a placed build
    std::string self;       // this program's resolved path (serve): what a server process it starts runs
                            // (server/home.h serverCommand)
    std::string bin;        // its helpers' folder (serve; server/home.h helperDirOf): nexus-signin-open, nexus-roadmap,
                            // nexus-secrets and the rest
    // serve --swap <fd> (docs/builds.md, "The swap"): the descriptor of the swap record the image before this one wrote,
    // whose drivers, services and store lock this image adopts; -1 for an ordinary start. --swap-back: this image is
    // the build swapped from, exec'd back by a new image that refused the record: it adopts it all again and drains.
    int swap = -1;
    bool swapBack = false;
};

// Who asks for a session: a client id (empty: none), the number of its first action in the session, the state format
// the window reads (sync/formats.h; 0: it stated none, as a window before formats, which reads format 1), and its
// Hello, when it stated one (a window from before Hello states only the format).
struct Client {
    std::string id;
    std::uint64_t next = 1;
    std::uint32_t format = 0;
    bool hasHello = false;
    sync::Hello hello;
    std::string udp;        // the numeric address to bind the session's UDP on (link/bootstrap.h); empty: every one
};

// The window's Hello: the one it stated, else that of a window from before Hello, which speaks its stated format.
sync::Hello helloOf(const Client& client);

// An id of 1 to 64 bytes, each a letter, digit, '-' or '_'.
bool validClientId(const std::string& id);

// The control socket's request for a session: "new", or "new <client> <next>", then " format <n>" when the window
// stated one, then " hello <hello>" (sync::helloText) when it stated a Hello, then " udp <address>" when it named the
// address its UDP goes to. A server from before formats, Hello or the address refuses a request with a word it does not
// know; `new` then asks again without the address, then without the Hello, then without the format, and prints that
// server's line, which states what that server speaks.
std::string newRequest(const Client& client);
// Reads a request newRequest makes; false for any other line.
bool parseNewRequest(const std::string& request, Client* out);
// The reply to a request for a session, before the link is made, decided on the window's Hello against the server's
// (sync::refusalOfWindow): empty when the window can be served, else the ERROR line that says, in one plain sentence,
// which end is too old (the server also logs it).
std::string formatRefusalReply(const Client& client, const sync::Hello& server = sync::kHello);

// The paths under `dir` (empty: $HOME/.nexus/server). False, with why, when there is no HOME (needed with --dir too) or
// the socket's path is longer than a Unix socket's address holds.
bool paths(const std::string& dir, Paths* out, std::string* why);

// The server: runs until `nexus-server stop`, SIGTERM or SIGINT, then ends every AI's driver and waits for them.
// Returns the exit status (server/start_order.h): 0 when another server answers that it is serving (it says so in one
// line), and after a stop; 3 when a writer held the store's lock for the whole wait and no server served; 1 when it
// could not start (readers that did not let go, a store that does not read, a socket that cannot be bound) or its store
// failed while it ran.
int serve(const Paths& p);
// An image exec'd by a swap (serve --swap) that cannot take the record: the binary the record names is exec'd back with
// it (--swap-back), which adopts it all again and drains (docs/builds.md, "A swap refused"). Returns, with the exit
// status, only when that cannot happen (this image was exec'd back already, or the exec failed): the process then
// ends, and its drivers with it, as at a crash.
int goBackFromSwap(const Paths& p, const std::string& why);
int servicesCommand(const Paths& p, const std::vector<std::string>& args);
// `nexus-server store check`: reads the store without changing it (store::Store::inspect, under its lock, shared) and
// prints one line of what it holds and what a server's open would do. Refused, in one line and exit 1, while a server
// has the store (it holds the lock): the store is not read under a writer.
int vaultWindow(const Paths& paths, const std::vector<std::string>& args, const std::string& self);
int historyCommand(const Paths& p, const std::vector<std::string>& args);
// `nexus-server archived-page <ai> <before>`, run by a window over its bootstrap (link/client_port.h requestArchived):
// a page of the AI's archived sessions with ids below `before` (0: from the newest), newest first (sync/hub.h
// Hub::archivedPage), as a state's bytes on standard output, exit 0; 1 for bad arguments or no server.
int archivedCommand(const Paths& p, const std::vector<std::string>& args);
// `nexus-server reply-image <session> <path>`: an image a reply names, for a window (server/reply_image.h).
int replyImageCommand(const Paths& p, const std::vector<std::string>& args);
int storeCommand(const Paths& p, const std::vector<std::string>& args);
// Asks the running server for a session, starting one (`self` serve) if none answers; prints its CONNECT line.
int newSession(const Paths& p, const std::string& self, const Client& client = {});
// Asks the running server to stop.
int stop(const Paths& p);
// Asks the running server to finish its open turns and exit with kDrainExit (server/drain.h).
int drain(const Paths& p);
int stale(const Paths& p);   // `nexus-server stale`: the drivers adopted from an older build still running, and why
int harnesses(const Paths& p);   // `nexus-server harnesses`: each harness's program, version, last check and update
// `nexus-server check-ais [--here | --static]`: each AI's readiness (server/ai_health.h) as a table. It asks the
// running server to check every AI now and waits for the verdicts; with no server, or with --here, it checks in this
// process (the same checks; macOS privacy may judge this process differently from the server); --static starts no
// driver. Exit 0 when every AI is ready, 1 when one is not, 2 when it could not check. `self` is this program's path.
int checkAIs(const Paths& p, const std::vector<std::string>& args, const std::string& self);
// install's canary (server/install.h Canary): each AI's driver of the placed build `build` (the drivers file's lines
// pinned to <dir>/builds/<build>/), started fresh with --check and never --check-provider, all at once, a verified
// Claude account's driver given that build's own helper held to its own manifest (server/ai_check.h canaryOfBuild);
// each AI's readiness in *ais. False with why when the AIs or the drivers file do not read.
bool canaryReadiness(const Paths& p, const std::string& build, std::vector<install::AIReady>* ais, std::string* why);
// `nexus-server housekeep [--dry-run]`: asks the running server for a housekeeping run now (docs/housekeeping.md),
// waits for its process to end, and prints what it did (housekeeping::statusMain). Exit 0 when it ran, 1 when the
// server refused or none answers, 2 for wrong arguments.
int housekeep(const Paths& p, const std::vector<std::string>& args);
// `nexus-server stop-turn <session|ai>`: a stop of that session's current turn, sent through the server.
int stopTurn(const Paths& p, const std::vector<std::string>& args);
// Asks the running server whether it serves, and from which build: prints its answer, `SERVING` and then
// `build <hash>` (or `build none`, a program outside the placed builds; ` draining` appended while draining). Exit 0
// when it serves, else 1.
int status(const Paths& p);
// `nexus-server config <verb> ...`: the accounts and AIs (server/config_repo.h, docs/accounts.md). path, check,
// history and remote work on the files and the repository directly; reload and restore ask the running server, which
// decides.
int config(const Paths& p, const std::vector<std::string>& args);
// nexus-server home (server/one_home.h): an AI's one home, on this server's machine.
int home(const Paths& p, const std::vector<std::string>& args);
// A control request to the running server whose answer is lines up to END (or one OK or ERROR line); false, with why,
// when no server answers or the answer is cut.
bool askControl(const Paths& p, const std::string& request, std::string* reply, std::string* why);
// `nexus-server ai-user plan|switch|back|show|sudoers|publish` (server/ai_user.h, docs/ai-users.md), on this server's
// machine; aiUserCommand is it with the machine given (ai_user_command.cpp).
int aiUser(const Paths& p, const std::vector<std::string>& args);
int aiUserCommand(const Paths& p, const std::vector<std::string>& args, const std::string& machine);

// Parses CFBundleShortVersionString from an XML Info.plist; empty when absent or malformed.
std::string plistShortVersion(std::string_view xml);
// Reads a process's start time in Unix epoch seconds for houseAdopt PID-reuse checking; nullopt when unavailable.
std::optional<std::int64_t> processStartUnixSeconds(pid_t pid);
// True when the kernel's start time for a child PID plausibly matches the start time recorded in housekeeping.status.
bool housePidMatches(std::int64_t recordedStartedSec, std::int64_t procStartedSec);
// Formats the nexus_version response (`server:` and `client:` lines).
std::string formatVersionReply(std::string_view serverVersion, const std::string& build,
    const std::string& commit, const std::vector<SwapClient>& activeLinks,
    const std::vector<SwapClient>& swappedLinks, const std::string& installedClientVersion);

} // namespace nexus::server
