// The production receiver, launched by a fake nova-bus hook. Only a zero exit from the receiver lets the fake bus
// acknowledge, just as it would on Redis. Each run owns its tools, child processes and receipts.
#include "server/bus_frame.h"
#include "server/bus_listener.h"
#include "socket_temp.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <chrono>
#include <climits>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using nexus::server::BusAccept;
using nexus::server::BusListeners;
using nexus::server::BusMessage;

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void writeFile(const fs::path& path, const std::string& data, bool executable = false) {
    std::ofstream file(path, std::ios::binary);
    file << data;
    file.close();
    require(file.good(), "could not write test fixture");
    if (executable) fs::permissions(path, fs::perms::owner_all);
}

struct Home {
    fs::path root;
    Home() {
        std::string pattern = nexus::socketTempRoot() + "/nexus-bus-test-XXXXXX";
        require(::mkdtemp(pattern.data()) != nullptr, ("could not create test home under " + nexus::socketTempRoot()).c_str());
        root = pattern;
        const auto bin = root / ".local/bin";
        fs::create_directories(bin);
        writeFile(bin / "nova-secrets", R"SH(#!/bin/sh
set -eu
[ "$1" = exec ] && [ "$2" = --only ] && [ "$3" = NOVA_BUS_PASSWORD ] && [ "$4" = -- ] || exit 71
shift 4
NOVA_BUS_PASSWORD=fixture-only; export NOVA_BUS_PASSWORD
exec "$@"
)SH", true);
        writeFile(bin / "nova-bus", R"SH(#!/bin/sh
set -eu
[ "$1" = hook ] && [ "$NOVA_BUS_USER" = bus ] && [ "$NOVA_BUS_PASSWORD" = fixture-only ] &&
    [ "$NOVA_BUS_REDIS" = 127.0.0.1:6379 ] || exit 72
words="$*"
shift
nexus=
while [ $# -gt 0 ]; do
    case "$1" in
        --as) inbox=$2 ;;
        --exec) receiver=$2 ;;
        --harness) [ "$2" = claude ] || exit 73 ;;
        --nexus-server) nexus=1; shift; continue ;;
        *) exit 74 ;;
    esac
    shift 2
done
# Its words, as it was run, in a file named for its inbox ('/' as '_').
key=$(printf '%s' "$inbox" | tr / _)
printf '%s\n' "$words" > "$HOME/$key.args"
if [ -n "$nexus" ]; then
    printf '%s\n' "$$" >> "$HOME/$key.launches"
    if [ "$inbox" = nexus/old ]; then
        # A nova-bus from before the prefixed names, which does not know --nexus-server.
        echo 'nova-bus hook: unknown flag --nexus-server; run: nova-bus hook -h' >&2
        exit 2
    fi
    trap 'exit 0' TERM
    printf 'HOOK OK name=%s\n' "$inbox" >&2
    mkfifo "$HOME/$key.wait"
    exec 3<> "$HOME/$key.wait"
    : > "$HOME/$key.blocked"
    while :; do IFS= read -r unused <&3 || :; done
fi
trap ': > "$HOME/$inbox.term"; exit 0' TERM
printf '%s\n' "$$" > "$HOME/$inbox.pid"
printf '%s\n' "$$" >> "$HOME/$inbox.launches"
printf '%s\n' "$receiver" > "$HOME/$inbox.receiver"
printf 'HOOK OK name=%s\n' "$inbox" >&2
if [ "$inbox" = slow ] || [ "$inbox" = hung ]; then
    # slow: releasing its presence takes 3 s (a slow Redis), within nova-bus's own 4 s bound on a clean exit.
    # hung: never answers its SIGTERM.
    if [ "$inbox" = slow ]; then
        trap 'sleep 3; : > "$HOME/slow.released"; exit 0' TERM
    else
        trap '' TERM
    fi
    mkfifo "$HOME/$inbox.wait"
    exec 3<> "$HOME/$inbox.wait"
    : > "$HOME/$inbox.blocked"
    while :; do IFS= read -r unused <&3 || :; done
fi
if [ "$inbox" = offline ]; then
    for attempt in 1 2; do
        printf 'nova-bus hook: redis at %s answered with an error; redis: %s; reconnecting\n' \
            "$NOVA_BUS_REDIS" "$NOVA_BUS_PASSWORD" >&2
    done
    # Block in the shell itself. A foreground child's startup can race a group SIGTERM
    # and leave the shell deferring its trap until the child exits.
    mkfifo "$HOME/$inbox.wait"
    exec 3<> "$HOME/$inbox.wait"
    : > "$HOME/$inbox.reported"
    IFS= read -r unused <&3
    exit 75
fi
if /bin/sh -c "$receiver" < "$HOME/$inbox.wire"; then
    : > "$HOME/$inbox.acked"
    exec /bin/sleep 30
fi
: > "$HOME/$inbox.refused"
exit 1
)SH", true);
    }
    ~Home() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

std::string firstLine(const fs::path& path) {
    std::ifstream file(path);
    std::string line;
    std::getline(file, line);
    return line;
}

int lineCount(const fs::path& path) {
    std::ifstream file(path);
    int n = 0;
    for (std::string line; std::getline(file, line);) ++n;
    return n;
}

template<class Predicate, class Accept>
void until(BusListeners& listeners, Predicate done, Accept accept, const char* timeout) {
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (!done()) {
        require(std::chrono::steady_clock::now() < deadline, timeout);
        auto fds = listeners.fds();
        const int wait = listeners.waitMs();
        const auto result = ::poll(fds.data(), fds.size(), wait < 0 ? 25 : std::min(wait, 25));
        require(result >= 0 || errno == EINTR, "poll failed");
        listeners.serve(accept);
    }
}

bool anyHas(const std::vector<std::string>& reports, const std::string& part) {
    return std::any_of(reports.begin(), reports.end(), [&](const std::string& r) { return r.find(part) != std::string::npos; });
}

// The prefixed names (the server's bus-names prefixed): each inbox hooked as nexus/<name> with --nexus-server, only
// while the server's mark is in place; an older nova-bus said once with the version needed, and not started again until
// it changes.
void prefixedNames(const fs::path& home, const fs::path& self) {
    std::vector<std::string> reports;
    BusListeners listeners(home.string(), self.string(), [&](const std::string& message) { reports.push_back(message); });
    listeners.setPrefixedNames(true);
    const auto wait = [](const std::string&, const BusMessage&) { return BusAccept::Wait; };
    const auto mark = home / ".config/nova-bus/nexus-server";

    // Without the mark no inbox is hooked: said once, naming the file and who makes it, and in the status.
    listeners.configure({{"named", "127.0.0.1:6379"}});
    until(listeners, [&] { return !reports.empty(); }, wait, "a missing mark was not said");
    require(reports[0].find(mark.string() + " is missing") != std::string::npos &&
            reports[0].find("the deploy creates it") != std::string::npos, "the missing mark's report is not plain");
    require(listeners.namesStatus().find(mark.string() + " is missing") != std::string::npos,
            "the status does not say the mark is missing");
    for (int pass = 0; pass < 50; ++pass) listeners.serve(wait);
    require(reports.size() == 1 && !fs::exists(home / "nexus_named.args"), "a hook started without the mark, or it was said twice");

    // With the mark: hooked as nexus/named, with --nexus-server.
    fs::create_directories(mark.parent_path());
    fs::permissions(mark.parent_path(), fs::perms::owner_all);
    writeFile(mark, "");
    fs::permissions(mark, fs::perms::owner_read | fs::perms::owner_write);
    until(listeners, [&] { return fs::exists(home / "nexus_named.blocked"); }, wait, "the prefixed hook did not start");
    require(firstLine(home / "nexus_named.args").starts_with("hook --as nexus/named --nexus-server --exec "),
            "the prefixed hook's words are wrong");
    require(listeners.namesStatus() == "message bus names: prefixed, nexus/<name>", "the status names a problem with the mark in place");

    // An older nova-bus: said once, with the versions needed, and not started again: no retry is due.
    listeners.configure({{"old", "127.0.0.1:6379"}});
    until(listeners, [&] { return anyHas(reports, "message bus for old: nova-bus here does not take --nexus-server"); },
          wait, "an older nova-bus was not said");
    require(anyHas(reports, "(nova-tools after v2.0.93 and nova-sprint after v2.0.64)"), "the versions needed were not named");
    require(!anyHas(reports, "hook exited"), "an older nova-bus was reported as a hook that exited");
    until(listeners, [&] { return listeners.waitMs() == INT_MAX; }, wait, "a retry is still due for an older nova-bus");
    for (int pass = 0; pass < 50; ++pass) listeners.serve(wait);
    require(lineCount(home / "nexus_old.launches") == 1, "an older nova-bus was started again");
    require(listeners.namesStatus().find("old: nova-bus here does not take --nexus-server") != std::string::npos,
            "the status does not say nova-bus is too old");

    // nova-bus replaced: the inbox is hooked again.
    std::ifstream script(home / ".local/bin/nova-bus");
    std::stringstream text;
    text << script.rdbuf() << "# replaced\n";
    writeFile(home / ".local/bin/nova-bus", text.str(), true);
    listeners.configure({{"old", "127.0.0.1:6379"}});
    until(listeners, [&] { return lineCount(home / "nexus_old.launches") == 2; }, wait, "a replaced nova-bus was not tried again");
    require(anyHas(reports, "nova-bus changed; hooking it again"), "the retry after nova-bus changed was not said");
    listeners.release();
}

// A delivery's helper hands the server a body in large pieces: its socket holds a quarter of a MiB unread, so a long
// body crosses in a few hand-offs, not thousands. macOS gives a local stream socket 8 KiB each way, and a 33 MiB body
// then took over 4,000 hand-offs between the helper and the server; on a loaded Mac that passed nova-bus's 8 s --exec
// deadline and "replacement listener received nothing" (CI, 2026-12-03). The server's end is widened as it accepts
// (BusListeners::Hook::receive), as this test's is.
void wideHandOff(const fs::path& home, const fs::path& self) {
    constexpr std::size_t held = 4 * nexus::server::kBusStageBuffer;
    const auto path = home / "wide.sock";
    const auto input = home / "wide.wire";
    writeFile(input, std::string(4 * held, 'w'));
    const int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    require(path.string().size() < sizeof address.sun_path, "the hand-off socket's path is too long");
    std::memcpy(address.sun_path, path.c_str(), path.string().size() + 1);
    require(listener >= 0 && ::bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0 &&
            ::listen(listener, 1) == 0, "could not open the hand-off socket");
    const pid_t helper = ::fork();
    if (helper == 0) {
        const int in = ::open(input.c_str(), O_RDONLY);
        if (in < 0 || ::dup2(in, STDIN_FILENO) < 0) _exit(126);
        ::execl(self.c_str(), self.c_str(), "server", "bus-deliver", path.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    require(helper > 0, "could not start the delivery helper");
    pollfd arrival{listener, POLLIN, 0};
    require(::poll(&arrival, 1, 8000) == 1, "the delivery helper did not connect");
    const int connection = ::accept(listener, nullptr, nullptr);
    ::close(listener);
    require(connection >= 0, "the delivery helper did not connect");
    require(nexus::server::widenBusSocket(connection), "a delivery socket could not be given a stage buffer each way");
    // Nothing is read until the helper has put a quarter of a MiB in the socket: with 8 KiB buffers it never can.
    int queued = 0;
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (true) {
        require(::ioctl(connection, FIONREAD, &queued) == 0, "could not ask how much the helper has handed over");
        if (static_cast<std::size_t>(queued) >= held) break;
        require(std::chrono::steady_clock::now() < deadline,
                "the delivery helper's socket holds less than a quarter of a MiB: a long body crosses in small pieces");
        pollfd more{connection, POLLIN, 0};
        ::poll(&more, 1, 5);
    }
    ::close(connection);
    int status = 0;
    while (::waitpid(helper, &status, 0) < 0 && errno == EINTR) {}
    require(WIFEXITED(status) && WEXITSTATUS(status) == 1, "the delivery helper did not refuse a delivery left unanswered");
}

void exercise(const fs::path& executable) {
    Home home;
    // The hook passes the helper invocation through sh -c. Real install paths can contain shell punctuation.
    const auto self = home.root / "test's nexus server";
    fs::create_symlink(executable, self);
    wideHandOff(home.root, self);
    std::vector<std::string> reports;
    BusListeners listeners(home.root.string(), self.string(), [&](const std::string& message) {
        require(message.find("fixture-only") == std::string::npos, "hook diagnostic disclosed the fake credential");
        reports.push_back(message);
    });
    // Each hook's exit is seen one look late, as when the hook exits just after a look. A pass that looked twice saw
    // a refused hook's exit at its second look, past the check for a refusal, and reported it as a failure: the flaky
    // "a refused delivery was reported as a hook failure" (CI, 2026-11-30, macOS and Linux). Every pass looks once.
    std::set<pid_t> exitSeen;
    listeners.setRunningCheck([&](pid_t pid, bool running) {
        if (running || exitSeen.contains(pid)) return running;
        exitSeen.insert(pid);
        return true;
    });
    std::vector<std::string> claims;
    listeners.setClaimed([&](const std::string& inbox) { claims.push_back(inbox); });
    writeFile(home.root / "reader.wire", "1730800000000-1\tsender\t1730800000000-0\ttopic\\tname\tfirst\\nsecond\\r\\\\end\n");
    listeners.configure({{"reader", "127.0.0.1:6379"}});

    int offers = 0;
    bool ready = false, admitted = false;
    std::vector<std::chrono::steady_clock::time_point> offeredAt;
    const auto accept = [&](const std::string& inbox, const BusMessage& message) {
        require(inbox == "reader", "delivery arrived at the wrong inbox");
        require(message.id == "1730800000000-1" && message.from == "sender" &&
                message.replyTo == "1730800000000-0", "message identity or reply reference changed");
        require(message.subject == "topic\tname" && message.body == "first\nsecond\r\\end", "TSV escapes lost");
        offeredAt.push_back(std::chrono::steady_clock::now());
        // Two refusals in a row, as for a signed-out recipient, then a deferral.
        if (++offers <= 2) return BusAccept::Retry;
        if (!ready) return BusAccept::Wait;
        admitted = true;
        return BusAccept::Admit;
    };
    until(listeners, [&] { return fs::exists(home.root / "reader.refused"); }, accept, "refused delivery was acknowledged or hung");
    // With the bare names (the default), the hook holds the AI's own name.
    require(firstLine(home.root / "reader.args").starts_with("hook --as reader --exec "), "the bare hook's words changed");
    until(listeners, [&] { return offers >= 4; }, accept, "listener failed to restart or hold a deferred message");
    std::ifstream launches(home.root / "reader.launches");
    int first = 0, second = 0, third = 0, extra = 0;
    require((launches >> first >> second >> third) && !(launches >> extra) && first != second && second != third,
            "deferred delivery restarted the hook instead of retaining its socket");
    // Each hook started claims the name once (its HOOK OK): the AI's rehook runs on it (BusInbox, SprintDesk::rehook),
    // as its new bus session leaves the sprint hook it made on the one before stale. A hook started again after its
    // inbox refused a delivery holds its claim (BusClaimGate): it ends at its next refused delivery before a rehook
    // could read it, and a rehook at each such restart was refused and logged twice a minute (Studio, 2026-12-03). So
    // only the first hook's claim has run, and the hold is said once.
    require(claims == std::vector<std::string>(1, "reader"), "a claim made while the inbox refuses ran the rehook");
    require(std::count_if(reports.begin(), reports.end(), [](const std::string& r) {
                return r.find("message bus for reader: its hook claims the name, but each delivery to it is refused") !=
                       std::string::npos; }) == 1,
            "the held claim was not said exactly once");
    // A refused message ends the hook by design: BusInbox reports why. The exit itself is not a fault to log.
    require(std::none_of(reports.begin(), reports.end(), [](const std::string& r) {
                return r.find("hook exited") != std::string::npos; }),
            "a refused delivery was reported as a hook failure");
    // The restart after a refusal backs off: 1 s, then 2 s for a second refusal in a row. A gap between two offers is
    // the wait plus the time the next hook takes to start and offer, which a loaded runner stretches by more than a
    // half second (CI, 2026-12-08: the second gap less than 500 ms longer than the first), so the gaps are only
    // bounded from below, which the wait guarantees; the schedule itself is bus_listener_backoff_test's.
    const auto firstGap = offeredAt[1] - offeredAt[0], secondGap = offeredAt[2] - offeredAt[1];
    require(firstGap >= 1s && secondGap >= 2s, "repeated refusals did not back off the hook restart");
    require(!fs::exists(home.root / "reader.acked"), "deferred delivery was acknowledged");
    ready = true;
    until(listeners, [&] { return admitted; }, accept, "listener did not admit the deferred message");
    // Taken, on the hook that stays: the held claim's rehook runs now, once.
    require(claims == std::vector<std::string>(2, "reader"), "the held claim did not run when a delivery was taken");
    const int admittedAt = offers;
    const auto holdUntil = std::chrono::steady_clock::now() + 100ms;
    until(listeners, [&] { return std::chrono::steady_clock::now() >= holdUntil; }, accept, "failed to hold delivery");
    require(offers == admittedAt && !fs::exists(home.root / "reader.acked"), "hook acknowledged before store flush");
    listeners.flushed();
    until(listeners, [&] { return fs::exists(home.root / "reader.acked"); }, accept, "hook failed to acknowledge after store flush");

    // The socket is private even from a same-user process that knows the exact command and message.
    std::string receiver;
    std::ifstream command(home.root / "reader.receiver");
    require(bool(std::getline(command, receiver)), "missing receiver command");
    const int wire = ::open((home.root / "reader.wire").c_str(), O_RDONLY);
    require(wire >= 0, "could not open spoofed message");
    const pid_t stranger = ::fork();
    if (stranger == 0) {
        ::alarm(4);
        if (::dup2(wire, STDIN_FILENO) < 0) _exit(126);
        ::close(wire);
        ::execl("/bin/sh", "sh", "-c", receiver.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    ::close(wire);
    require(stranger > 0, "could not start unrelated helper");
    int strangerStatus = 0;
    until(listeners, [&] { return ::waitpid(stranger, &strangerStatus, WNOHANG) == stranger; },
          accept, "unrelated helper did not exit");
    require(offers == admittedAt && WIFEXITED(strangerStatus) && WEXITSTATUS(strangerStatus) != 0 &&
            WEXITSTATUS(strangerStatus) < 126, "unrelated process delivered on another inbox socket");

    // A large bus message goes to the attachment receiver; the narrower driver JSON-line limit does not apply, and no
    // message is refused for its size (owner, 2026-11-30): this one is past the 32 MiB the bus once refused.
    // Its body is staged as it arrives, never all in memory: the message holds it as a file already unlinked from the
    // staging directory, so that directory shows nothing.
    const std::string largeBody(33 * 1024 * 1024 + 1, 'a');
    writeFile(home.root / "replacement.wire", "1730800000001-1\tsender\t-\tanother\t" + largeBody + "\n");
    const auto staging = home.root / "staging";
    fs::create_directory(staging);
    const int stagingFd = ::open(staging.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    require(stagingFd >= 0, "could not open the staging directory");
    listeners.setStagingDir(stagingFd);
    listeners.configure({{"replacement", "127.0.0.1:6379"}});
    bool offered = false;
    const auto replacement = [&](const std::string& inbox, const BusMessage& message) {
        require(inbox == "replacement" && message.replyTo.empty(), "wrong recipient or absent reply reference");
        require(message.body.empty() && message.bodyFile && message.bodySize() == largeBody.size(),
                "a large bus message body was held in memory, not staged");
        std::string read(64 * 1024, '\0');
        for (std::uint64_t at = 0; at < largeBody.size();) {
            const auto n = ::pread(message.bodyFile->fd, read.data(), read.size(), static_cast<off_t>(at));
            require(n > 0 && std::string_view(read.data(), static_cast<std::size_t>(n)) ==
                                 std::string_view(largeBody).substr(at, static_cast<std::size_t>(n)),
                    "large bus message body changed in transport");
            at += static_cast<std::uint64_t>(n);
        }
        require(fs::is_empty(staging), "a staged body shows in the staging directory");
        offered = true;
        return BusAccept::Admit;
    };
    until(listeners, [&] { return offered; }, replacement, "replacement listener received nothing");
    int pid = -1;
    std::ifstream(home.root / "replacement.pid") >> pid;
    require(pid > 0, "missing replacement hook PID");
    listeners.configure({});
    listeners.flushed();
    until(listeners, [&] { return ::kill(pid, 0) < 0 && errno == ESRCH; }, replacement, "removed recipient still holds a bus hook");
    require(!fs::exists(home.root / "replacement.acked"), "revoked recipient acknowledged an unflushed message");

    // A sender whose name holds '/', which no AI outside Nexus may have (owner, 2026-11-30): read whole and offered,
    // so that the inbox refuses and acknowledges it (BusInbox::receive), not taken as a broken envelope that blocks
    // every message behind it.
    writeFile(home.root / "slash.wire", "1730800000002-1\tnexus/rowan\t-\tsubject\tbody\n");
    listeners.configure({{"slash", "127.0.0.1:6379"}});
    std::string slashFrom;
    const auto slash = [&](const std::string& inbox, const BusMessage& message) {
        require(inbox == "slash", "the slashed sender's message arrived at the wrong inbox");
        slashFrom = message.from;
        return BusAccept::Admit;
    };
    until(listeners, [&] { return !slashFrom.empty(); }, slash, "a sender whose name holds '/' was not offered");
    require(slashFrom == "nexus/rowan", "the slashed sender's name changed");
    listeners.flushed();
    until(listeners, [&] { return fs::exists(home.root / "slash.acked"); }, slash, "the slashed sender's message was not acknowledged");
    std::ifstream(home.root / "slash.pid") >> pid;
    listeners.configure({});
    until(listeners, [&] { return ::kill(pid, 0) < 0 && errno == ESRCH; }, slash, "the slash hook did not exit");

    // The real hook stays alive and retries an unavailable Redis. Its free-form stderr can carry sensitive data.
    const auto beforeOutage = reports.size();
    listeners.configure({{"offline", "127.0.0.1:6379"}});
    until(listeners, [&] { return reports.size() > beforeOutage && fs::exists(home.root / "offline.reported"); },
          replacement, "Redis outage was silent");
    listeners.serve(replacement); // both diagnostics are now in the hook's pipe or already consumed
    std::ifstream(home.root / "offline.pid") >> pid;
    require(pid > 0 && ::kill(pid, 0) == 0, "fake hook ended instead of waiting for Redis");
    require(reports.size() == beforeOutage + 1 && reports.back() ==
            "message bus for offline: the bus is unavailable; check its Redis endpoint and credentials",
            "repeated outages did not produce one safe diagnostic");
    listeners.configure({});
    until(listeners, [&] { return ::kill(pid, 0) < 0 && errno == ESRCH; }, replacement, "offline hook did not exit");
    require(fs::exists(home.root / "offline.term"), "hook never received SIGTERM to release its Redis presence");

    // A release is waited for until the hook has exited: one that takes 3 s to delete its presence key (a slow Redis)
    // is not killed part way (models/BusRelease.tla Kill). The wait was 2.5 s, short of nova-bus's own 4 s bound, and
    // a killed hook's key outlives it by its 30 s TTL, which the next server's hook waits out.
    listeners.configure({{"slow", "127.0.0.1:6379"}});
    until(listeners, [&] { return fs::exists(home.root / "slow.blocked"); }, replacement, "slow hook did not start");
    std::ifstream(home.root / "slow.pid") >> pid;
    require(pid > 0, "missing slow hook PID");
    listeners.configure({});
    until(listeners, [&] { return ::kill(pid, 0) < 0 && errno == ESRCH; }, replacement, "slow hook did not exit");
    require(fs::exists(home.root / "slow.released"), "a hook still releasing its inbox was killed before it finished");

    // A hook that never answers is killed past the wait, and that is said: its key stays until its TTL.
    listeners.setReleaseWait(300ms);
    listeners.configure({{"hung", "127.0.0.1:6379"}});
    until(listeners, [&] { return fs::exists(home.root / "hung.blocked"); }, replacement, "hung hook did not start");
    std::ifstream(home.root / "hung.pid") >> pid;
    require(pid > 0, "missing hung hook PID");
    const auto beforeHung = reports.size();
    listeners.release();
    require(::kill(pid, 0) < 0 && errno == ESRCH, "a hook that ignored its release was left running");
    require(reports.size() == beforeHung + 1 &&
            reports.back().starts_with("message bus for hung: the hook did not exit within 300 ms"),
            "a hook killed for not releasing its inbox was not reported");
    prefixedNames(home.root, self);
}
} // namespace

int main(int argc, char** argv) {
    // The server starts its own processes as `<program> server <verb>` (server/home.h serverCommand): this test
    // program stands in for the one program, so it takes the server word as nexus does.
    if (argc > 2 && std::string(argv[1]) == "server") {
        argv[1] = argv[0];
        ++argv;
        --argc;
    }
    if (argc == 3 && std::string(argv[1]) == "bus-deliver") return nexus::server::busDeliver(argv[2]);
    try {
        exercise(fs::canonical(argv[0]));
        return 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "bus listener functional: %s\n", ex.what());
        return 1;
    }
}
