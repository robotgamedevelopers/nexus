// The server mode of the one program, nexus (launch_mode.h): `nexus server <verb> ...`, or `nexus-server <verb> ...`
// through the compatibility link of that name. See server.h. Every start of a server process from here (serve,
// service-child, bus-deliver) names this program and the server word, so it runs in server mode whatever its name.
//
// Usage: nexus-server new [--dir DIR] [--client ID --next N]
//                                         a session for a window: prints `NEXUS CONNECT <port> <key>` and exits; with
//                                         --client, the window's id and the number of its first action in the session;
//                                         NEXUS_STATE_FORMAT in its environment, the state format the window reads
//                                         (sync/formats.h), which the line then states after the key; with
//                                         NEXUS_ASK_RUNNING=1 there, it asks only a running server and starts none
//                                         (a window reconnecting: link/bootstrap.h)
//        nexus-server serve [--dir DIR]   the server itself (new starts it when none runs); exits 0, saying so, only
//                                         when another server answers that it is serving; 3 when the store's lock is
//                                         held for the whole wait by a server neither serving nor ending; 1 when it
//                                         could not start (readers that did not let go among the reasons)
//        nexus-server serve --dir DIR --swap FD [--swap-back]
//                                         a server exec'd in place of a running one (docs/builds.md, "The swap"):
//                                         FD is the swap record the image before wrote; it adopts every driver and
//                                         service named there, or, refusing it, execs that image back (--swap-back)
//                                         with the record, which adopts it all again and drains. Only a server runs this
//        nexus-server store check [--dir DIR]
//                                         reads the store without changing it; refused while a server has it
//        nexus-server stop [--dir DIR]    stops the running server
//        nexus-server drain [--dir DIR]   asks the running server to finish open turns and exit for a handover
//        nexus-server status [--dir DIR]  asks the running server: SERVING, and the build it runs from
//        nexus-server harnesses [--dir DIR]
//                                         each harness an AI uses: its program, version, last check and update, and
//                                         how to update it by hand (docs/harness-updates.md)
//        nexus-server stale [--dir DIR]   the drivers an install adopted from an older build that still run, and why
//                                         each is kept (docs/builds.md, "The swap")
//        nexus-server builds <verb> ... [--dir DIR]
//                                         the installed builds under DIR/builds (server/builds.h, docs/builds.md):
//                                         place, hash, formats, list, verify, current, back, prune, remove, help
//        nexus-server handover [<hash>|resume|status|help] [--dir DIR]
//                                         replaces the running server with a placed build under an OS lock, or
//                                         resumes an interrupted handover (server/handover.h, docs/builds.md)
//        nexus-server setup [--harness H] [--account NAME] [--workspace DIR] [--binary PATH] [--sandboxed]
//                           [--no-login-item] [--dry-run] [--dir DIR]
//                                         the first install from a build tree: test, place, the drivers' Python, one
//                                         AI's config, the login item, SERVING (server/setup.h, docs/setup.md)
//        nexus-server supervise [--start|status|unit ...|help] [--dir DIR]
//                                         keeps the current placed build serving across boots, drain handovers, and
//                                         post-start build failures (server/supervision.h, docs/builds.md)
//        nexus-server check-ais [--here | --static] [--dir DIR]
//                                         each AI's readiness (server/ai_health.h): asks the running server to check
//                                         every AI now and prints the table; --here checks in this process, --static
//                                         without starting a driver; exit 0 when every AI is ready
//        nexus-server ai-user plan|switch <ai> <user> [--memory DIR] | back <ai> [--plan] | show [<ai>]
//                       | sudoers [<user>...] | publish [--force] [--dir DIR]
//                                         an AI's harness run as its own Unix user, or as the person again
//                                         (server/ai_user.h, docs/ai-users.md)
//        nexus-server ai-launch <user>    run by sudo as that user only: the launcher of one AI's driver
//        nexus-server ai-tree <op> ...    run as root by ai-user switch and back: the folder walk (server/ai_tree.h)
//        nexus-server housekeep [--dry-run] [--dir DIR]
//                                         asks the running server for a housekeeping run now (docs/housekeeping.md),
//                                         waits for it and prints what it did; --dry-run removes nothing and says
//                                         what would go
//        nexus-server housekeeping [--dir DIR]
//                                         what the last housekeeping run did (DIR/housekeeping.status); every line
//                                         of every run is in DIR/housekeeping.log
//        nexus-server housekeep-run ... --dir DIR
//                                         one run in this process: what the server starts (server/housekeeping_posix.h)
//        nexus-server config <verb> [--dir DIR]
//                                         the accounts and AIs, DIR/nexus-config/accounts.json and ais.json
//                                         (docs/accounts.md): path, check, reload, history, restore <commit>,
//                                         remote [<url> | --clear]; and sign-in <account>, which waits while the
//                                         person signs the account in in the browser from nexus's window, and prints
//                                         `signed in` or `refused: <why>` (docs/secrets.md "Sign-in")
//
// DIR is $HOME/.nexus/server unless given (server/home.h): the settings file config, the control socket server.sock,
// the log server.log and the store store/ live there, and the file drivers, which names each AI's driver
// (server/driver_table.h):
//   driver <harness> <program> [<argument>...]
//   ai <name> <harness> [<directory>]
// The harness logins, accounts/<name>/, are always under $HOME/.nexus/server, whatever DIR is: a driver finds its
// account there by its --account.

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <unistd.h>
#else
#include <unistd.h>
#endif

#include <fcntl.h>
#if defined(__linux__)
#include <sched.h>
#endif

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "launch_mode.h"
#include "link/bootstrap.h"
#include "no_core.h"
#include "program_modes.h"
#include "server/ai_launch.h"
#include "server/ai_tree.h"
#include "server/builds.h"
#include "server/bus_listener.h"
#include "server/handover.h"
#include "server/home.h"
#include "server/housekeeping_posix.h"
#include "server/test_seams.h"
#include "server/install.h"
#include "server/log_stamp.h"
#include "server/server.h"
#include "server/service_process.h"
#include "server/setup.h"
#include "server/supervision.h"
#include "server/mock_signin.h"
#include "driver/scripted.h"
#include "server/house.h"
#include "sync/formats.h"
#include "wsl_version.h"

namespace {

int usage() {
    std::fprintf(stderr, "usage: nexus server <verb> ... (nexus-server <verb> ... is the same):\n"
                         "       nexus-server new [--dir DIR] [--client ID --next N]\n"
                         "       nexus-server serve|stop|drain|status|stale|harnesses [--dir DIR]\n"
                         "       nexus-server stop-turn <session|ai> [--dir DIR]   (stop that AI's current turn)\n"
                         "       nexus-server builds <verb> ... [--dir DIR]   (`nexus-server builds help`)\n"
                         "       nexus-server handover [<hash>|resume|status|help] [--dir DIR]\n"
                         "       nexus-server setup [--harness H] [--account NAME] [--workspace DIR] [--sandboxed] [--no-login-item]\n"
                         "                          [--dry-run]\n"
                         "                          (the first install, from the build tree: `setup help`)\n"
                         "       nexus-server install <build-dir|hash> [--evidence <file>] [--dir DIR]   (`install help`)\n"
                         "       nexus-server supervise [--start|status|unit ...|help] [--dir DIR]\n"
                         "       nexus-server services check|reload|status [--dir DIR]\n"
                         "       nexus-server config path|check|reload|history [--dir DIR]\n"
                         "       nexus-server config restore <commit> | remote [<url>|--clear] [--dir DIR]\n"
                         "       nexus-server config sign-in <account> [--dir DIR]\n"
                         "       nexus-server store check [--dir DIR]\n"
                         "       nexus-server check-ais [--here | --static] [--dir DIR]   (each AI's readiness)\n"
                         "       nexus-server ai-user plan|switch|back|show|sudoers|publish ...   (docs/ai-users.md)\n"
                         "       nexus-server mock-driver|mock-signin ...   (the Mock provider: docs/setup.md)\n"
                         "       nexus-server edges [--roadmap] [--dir DIR]   (the rough edges the AIs reported)\n"
                         "       nexus-server asked [ROUND] [--dir DIR]   (the rounds of the three questions, and the answers)\n"
                         "       nexus-server home plan|make <ai> [--repo URL] [--old DIR]... | moved <ai> <dir> | show [<ai>]\n"
                         "       nexus-server housekeep [--dry-run] [--dir DIR]   (clean up now: docs/housekeeping.md)\n"
                         "       nexus-server housekeeping [--dir DIR]   (what the last clean-up did)\n"
                         "  accounts and ais: DIR/nexus-config/accounts.json, ais.json (docs/accounts.md)\n"
                         "ID is 1 to 64 letters, digits, '-' or '_'; N is a number from 1\n"
                         "DIR ($HOME/.nexus/server unless given) holds the file drivers, read at each prompt, with lines\n"
                         "  driver <harness> <program> [<argument>...]    and    ai <name> <harness> [<directory>]\n");
    return 2;
}

// This program's own path, to start the server with.
#if defined(__APPLE__)
std::string selfPath() {
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buf(size + 1, 0);
    if (_NSGetExecutablePath(buf.data(), &size) != 0)
        return std::string();
    char* real = realpath(buf.data(), nullptr);
    if (real == nullptr)
        return std::string(buf.data());
    std::string out(real);
    std::free(real);
    return out;
}
#else
// /proc/self/exe itself when its target cannot be resolved: it still starts this program, even one replaced on disk.
// Empty, with the cause on standard error, only when it cannot be read at all.
std::string selfPath() {
    const char* const exe = "/proc/self/exe";
    char* real = realpath(exe, nullptr);
    if (real != nullptr) {
        std::string out(real);
        std::free(real);
        return out;
    }
    const int realpathError = errno;
    if (access(exe, X_OK) == 0) {
        return exe;
    }
    std::fprintf(stderr, "nexus-server: cannot find this program's own path to start the server with: realpath(%s): "
        "%s (is /proc mounted?)\n", exe, std::strerror(realpathError));
    return std::string();
}
#endif

} // namespace

int nexusServerMain(int argc, char** argv) {
    // `nexus-server server <verb>` (the compatibility name with the server word after it, as a start from here names
    // it when this program is that name) is `nexus-server <verb>`.
    if (argc >= 2 && std::string(argv[1]) == nexus::kServerModeWord) {
        argv[1] = argv[0];
        ++argv;
        --argc;
    }
    // The relay that stamps what the server and what it starts write to server.log (server/log_stamp.h).
    if (argc >= 2 && std::strcmp(argv[1], "log-relay") == 0)
        return argc == 2 ? nexus::server::logstamp::relayMain() : usage();
    // A server or a supervisor writing to server.log stamps each line with its time, its own and those of everything it
    // starts (server/log_stamp.h), before it writes anything.
    if (argc >= 2 && (std::strcmp(argv[1], "serve") == 0 || std::strcmp(argv[1], "supervise") == 0)) {
        const nexus::server::logstamp::Installed stamped = nexus::server::logstamp::stampThisProcess(
            nexus::server::serverCommand(selfPath()), nexus::server::logstamp::systemWallMs);
        if (!stamped.note.empty()) std::fprintf(stderr, "nexus-server: %s\n", stamped.note.c_str());
    }
    // No core file holds a secret this process wrote (no_core.h).
    if (!nexus::noCoreDumps()) {
        std::fprintf(stderr, "nexus-server: core dumps could not be turned off: %s\n", std::strerror(errno));
    }
    if (argc < 2)
        return usage();
    const std::string command = argv[1];
    if (command == "bus-deliver") return argc == 3 ? nexus::server::busDeliver(argv[2]) : usage();
    // The launcher of an AI's driver as the AI's own Unix user (server/ai_launch.h): sudo starts it, as that user,
    // with no home of nexus's to read, so it is answered before anything looks for one.
    if (command == nexus::server::aiuser::kLaunchVerb) return nexus::server::aiuser::launchMain(argc - 2, argv + 2);
    // The switch-over's folder walk (server/ai_tree.h): root runs it through the person's sudo, so it too is answered
    // before anything looks for a home (and writes nothing there).
    if (command == nexus::server::aiuser::kTreeVerb) return nexus::server::aiuser::treeMain(argc - 2, argv + 2);
    // The Mock provider (docs/mock.md, "The Mock provider"): its driver and its sign-in helper, each with
    // argv[0] the verb.
    if (command == "mock-driver") return nexus::driver::mockDriverMain(argc - 1, argv + 1);
    if (command == "mock-signin") return nexus::server::mockSigninMain(argc - 1, argv + 1);
    if (command == "service-child")
        return nexus::server::runServiceChild(argc, argv);
    std::string dir;
    nexus::server::Client client;
    bool haveNext = false;
    int swapFd = -1;
    bool swapBack = false;
    std::vector<std::string> configArgs;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--dir") == 0 && i + 1 < argc) {
            dir = argv[++i];
        } else if (command == "serve" && std::strcmp(argv[i], "--swap") == 0 && i + 1 < argc) {
            // The swap (docs/builds.md, "The swap"): the descriptor of the swap record the image before this one wrote.
            char* end = nullptr;
            const long fd = std::strtol(argv[++i], &end, 10);
            if (end == argv[i] || *end != 0 || fd < 0 || fd > 1000000)
                return usage();
            swapFd = static_cast<int>(fd);
            // Close-on-exec at once: nothing this image starts (a config git, a helper) inherits the record; only an exec
            // back with it (goBackFromSwap) clears it again.
            const int flags = ::fcntl(swapFd, F_GETFD);
            if (flags >= 0) (void)::fcntl(swapFd, F_SETFD, flags | FD_CLOEXEC);
        } else if (command == "serve" && std::strcmp(argv[i], "--swap-back") == 0) {
            swapBack = true;
        } else if (command == "new" && std::strcmp(argv[i], "--client") == 0 && i + 1 < argc) {
            client.id = argv[++i];
        } else if (command == "new" && std::strcmp(argv[i], "--next") == 0 && i + 1 < argc) {
            char* end = nullptr;
            client.next = std::strtoull(argv[++i], &end, 10);
            haveNext = true;
            if (end == argv[i] || *end != 0 || client.next == 0)
                return usage();
        } else if (command == "config" || command == "store" || command == "builds" || command == "handover" ||
                   command == "install" || command == "setup" || command == "supervise" || command == "services" || command == "history-page" || command == "archived-page" || command == "reply-image" ||
                   command == "vault-window" || command == "check-ais" || command == "stop-turn" ||
                   command == "edges" || command == "asked" || command == "home" || command == "ai-user" ||
                   command == "housekeep" || command == "housekeeping" || command == "housekeep-run") {
            configArgs.push_back(argv[i]);
        } else {
            return usage();
        }
    }
    if (haveNext != !client.id.empty() || (!client.id.empty() && !nexus::server::validClientId(client.id)))
        return usage();
    nexus::server::Paths paths;
    std::string why;
    if (!nexus::server::paths(dir, &paths, &why)) {
        std::fprintf(stderr, "nexus-server: %s\n", why.c_str());
        return 1;
    }
    if (command == "edges" || command == "asked") {
        // The house (docs/house.md): what the AIs reported and answered, read from DIR/house; changes nothing.
        const bool roadmap = command == "edges" && configArgs.size() == 1 && configArgs[0] == "--roadmap";
        if ((command == "edges" && !configArgs.empty() && !roadmap) || (command == "asked" && configArgs.size() > 1))
            return usage();
        std::string out;
        const int code = command == "edges" ? nexus::server::house::edgesCommand(paths.dir + "/house", roadmap, &out)
            : nexus::server::house::askedCommand(paths.dir + "/house", configArgs.empty() ? "" : configArgs[0], &out);
        std::fputs(out.c_str(), code == 0 ? stdout : stderr);
        return code;
    }
    if (command == "vault-window") return nexus::server::vaultWindow(paths, configArgs, selfPath());
    if (command == "history-page") return nexus::server::historyCommand(paths, configArgs);
    if (command == "archived-page") return nexus::server::archivedCommand(paths, configArgs);
    if (command == "reply-image") return nexus::server::replyImageCommand(paths, configArgs);
    if (command == "services")
        return nexus::server::servicesCommand(paths, configArgs);
    if (command == "new") {
        // The state format the window reads, which it states in the environment (sync/formats.h); unset or not a
        // number from 1, the window states none and reads format 1.
        if (const char* stated = std::getenv(nexus::sync::kStateFormatVariable)) {
            char* end = nullptr;
            const unsigned long format = std::strtoul(stated, &end, 10);
            if (end != stated && *end == 0 && format != 0 && format < 1000000000UL) {
                client.format = static_cast<std::uint32_t>(format);
            }
        }
        // Its Hello (sync/formats.h), from a window of format 4 on. One that does not read is said and left out: the
        // server then goes by the format alone, as with a window from before Hello.
        if (const char* hello = std::getenv(nexus::sync::kHelloVariable)) {
            std::string helloWhy;
            if (nexus::sync::readHello(hello, &client.hello, &helloWhy)) {
                client.hasHello = true;
            } else {
                std::fprintf(stderr, "nexus-server: %s is %s; going by the state format alone\n",
                    nexus::sync::kHelloVariable, helloWhy.c_str());
            }
        }
        // The address the window sends its UDP to (link/bootstrap.h kUdpAddressVariable): the session is bound on it
        // alone. One that is not a numeric address is said and left out: the session then binds every interface.
        if (const char* udp = std::getenv(nexus::link::kUdpAddressVariable)) {
            if (nexus::link::udpAddressUsable(udp)) {
                client.udp = udp;
            } else {
                std::fprintf(stderr, "nexus-server: %s is not a numeric address; binding every interface\n",
                    nexus::link::kUdpAddressVariable);
            }
        }
        // A window that has heard a server asks only a running one (link/bootstrap.h kAskRunningVariable): a server
        // stopped on purpose stays stopped, and a replacement build comes up by the service, never by a window's
        // reconnect.
        const char* askRunning = std::getenv(nexus::link::kAskRunningVariable);
        const bool start = askRunning == nullptr || std::strcmp(askRunning, "1") != 0;
        return nexus::server::newSession(paths, start ? selfPath() : std::string(), client);
    }
    if (command == "serve") {
        // The sandbox's bwrap and socat that the build made beside this program on Linux (cmake/sandbox.cmake), for
        // the Claude driver to find (drivers/claude/src/tools.ts; on macOS it only keeps tools from writing there):
        // from this program's own path only, over any value it was started with (server/home.h sandboxBinOf).
        const std::string bin = nexus::server::sandboxBinOf(selfPath());
        if (bin.empty()) {
            unsetenv(nexus::server::kSandboxBinVariable);
        } else {
            setenv(nexus::server::kSandboxBinVariable, bin.c_str(), 1);
        }
        // The build this program is in, held for the server's life so that no prune removes it while it runs; one
        // being removed as this starts refuses the start.
        nexus::server::builds::BuildHold hold;
        const std::string self = selfPath();
        const nexus::store::Status held = nexus::server::builds::holdBuild(self, hold);
        if (!held.is_ok()) {
            if (swapFd >= 0) {
                paths.swap = swapFd;
                paths.swapBack = swapBack;
                return nexus::server::goBackFromSwap(paths, held.message());
            }
            std::fprintf(stderr, "nexus-server: %s\n", held.message().c_str());
            return 1;
        }
        paths.build = hold.hash();
        // A copy of the hold's descriptor, well clear of 0 to 3, for each driver to inherit: the build stays held while any
        // driver started from it lives, whichever image holds that driver after a swap (docs/builds.md "The swap").
        if (hold.fd() >= 0) paths.buildHold = ::fcntl(hold.fd(), F_DUPFD_CLOEXEC, 10);
        paths.self = self;
        if (swapBack && swapFd < 0)
            return usage();
        paths.swap = swapFd;
        paths.swapBack = swapBack;
        paths.bin = nexus::server::helperDirOf(self);
        return nexus::server::serve(paths);
    }
    if (command == "stop") {
        return nexus::server::stop(paths);
    }
    if (command == "stop-turn") {
        return nexus::server::stopTurn(paths, configArgs);
    }
    if (command == "harnesses") {
        return nexus::server::harnesses(paths);
    }
    if (command == "stale") {
        return nexus::server::stale(paths);
    }
    if (command == "drain") {
        return nexus::server::drain(paths);
    }
    if (command == "status") {
        return nexus::server::status(paths);
    }
    if (command == "builds") {
        nexus::server::builds::Result r;
        const int code = nexus::server::builds::command(paths.dir, configArgs, {}, r);
        for (const std::string& line : r.out) {
            std::printf("%s\n", line.c_str());
        }
        std::fflush(stdout);
        for (const std::string& line : r.err) {
            std::fprintf(stderr, "nexus-server: builds: %s\n", line.c_str());
        }
        return code;
    }
    if (command == "handover") {
        nexus::server::handover::Result r;
        const int code = nexus::server::handover::command(paths.dir, configArgs, {}, r);
        for (const std::string& line : r.out) {
            std::printf("%s\n", line.c_str());
        }
        std::fflush(stdout);
        for (const std::string& line : r.err) {
            std::fprintf(stderr, "nexus-server: handover: %s\n", line.c_str());
        }
        return code;
    }
    if (command == "install") {
        nexus::server::install::Result r;
        // The canary (install.h): each AI's driver of a placed build, started fresh with --check, no provider asked.
        const nexus::server::install::Canary canary = [&paths](const std::string& build,
                                                               std::vector<nexus::server::install::AIReady>* ais,
                                                               std::string* why) {
            return nexus::server::canaryReadiness(paths, build, ais, why);
        };
        const int code = nexus::server::install::command(paths.dir, paths.home, configArgs, r, canary);
        for (const std::string& line : r.out) {
            std::printf("%s\n", line.c_str());
        }
        std::fflush(stdout);
        for (const std::string& line : r.err) {
            std::fprintf(stderr, "nexus-server: install: %s\n", line.c_str());
        }
        return code;
    }
    if (command == "setup") {
        nexus::server::setup::Context ctx;
        ctx.serverDir = paths.dir;
        ctx.home = paths.home;
        ctx.self = selfPath();
        if (const char* path = std::getenv("PATH")) ctx.path = path;
#if defined(__APPLE__)
        ctx.macos = true;
#endif
        ctx.window = nexus::programHasWindow();
        char host[256] = {};
        if (gethostname(host, sizeof host - 1) == 0) ctx.hostName = host;
        if (const char* desktop = std::getenv("XDG_CURRENT_DESKTOP")) ctx.desktop = desktop;
#if !defined(__APPLE__)
        // Inside WSL the window is the Windows build (setup.h, --window); with no systemd the server has no login item.
        ctx.wsl = std::getenv("WSL_DISTRO_NAME") != nullptr || ::access("/proc/sys/fs/binfmt_misc/WSLInterop", F_OK) == 0;
        ctx.systemd = ::access("/run/systemd/system", F_OK) == 0;
        // Windows needs WSL2: setup refuses WSL1 (wsl_version.h).
        if (ctx.wsl) {
            std::ifstream release("/proc/sys/kernel/osrelease");
            std::string text;
            std::getline(release, text);
            ctx.wsl1 = nexus::isWsl1(text);
            if (const char* distro = std::getenv("WSL_DISTRO_NAME")) ctx.distro = distro;
        }
#endif
        long allowed = 0;
#if defined(__linux__)
        cpu_set_t mask;
        if (sched_getaffinity(0, sizeof mask, &mask) == 0) allowed = CPU_COUNT(&mask);
#endif
        ctx.cores = nexus::server::setup::testJobs(sysconf(_SC_NPROCESSORS_ONLN), allowed);
        nexus::server::setup::Result r;
        const int code = nexus::server::setup::command(ctx, configArgs, r);
        for (const std::string& line : r.out) {
            std::printf("%s\n", line.c_str());
        }
        std::fflush(stdout);
        for (const std::string& line : r.err) {
            std::fprintf(stderr, "nexus-server: setup: %s\n", line.c_str());
        }
        return code;
    }
    if (command == "supervise") {
        nexus::server::supervision::Result r;
        const int code = nexus::server::supervision::command(paths.dir, paths.home, configArgs, {}, r);
        for (const std::string& line : r.out) {
            std::printf("%s\n", line.c_str());
        }
        std::fflush(stdout);
        for (const std::string& line : r.err) {
            std::fprintf(stderr, "nexus-server: supervise: %s\n", line.c_str());
        }
        return code;
    }
    if (command == "config") {
        return nexus::server::config(paths, configArgs);
    }
    if (command == "housekeep-run")
        return nexus::housekeeping::runMain(configArgs, paths.dir, nexus::server::seams::houseHoldMs());
    if (command == "housekeeping") return configArgs.empty() ? nexus::housekeeping::statusMain(paths.dir) : usage();
    if (command == "housekeep") return nexus::server::housekeep(paths, configArgs);
    if (command == "check-ais") {
        return nexus::server::checkAIs(paths, configArgs, selfPath());
    }
    if (command == "home") {
        return nexus::server::home(paths, configArgs);
    }
    if (command == "ai-user") {
        return nexus::server::aiUser(paths, configArgs);
    }
    if (command == "store") {
        return nexus::server::storeCommand(paths, configArgs);
    }
    return usage();
}
