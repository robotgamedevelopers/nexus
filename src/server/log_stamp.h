// The time at the start of every line of server.log (docs/builds.md "The server's log").
//
// Each line the server, its supervisor, and every process they start (drivers, helpers, git, services' children)
// write to server.log starts with the time it was written, in UTC to the millisecond, in one fixed format and width:
//
//   2026-12-01T01:00:55.123Z nexus-server: serving on /home/me/.nexus/server/server.sock
//
// A `serve` or `supervise` process whose standard error is a regular file (server.log, as `new`, the supervisor, a
// handover and the launch agent all start it) stamps it (stampThisProcess):
//   - its own lines (stdio's stderr, and stdout when that is the same file) go to the file at once, each stamped as it
//     is written, from the clock given;
//   - its descriptors 2 (and 1, when the same file) become a pipe to a relay, `nexus-server log-relay` (relayMain), a
//     process of its own session that stamps each line as it writes it to the file and ends when the last process
//     holding the pipe ends. Everything the server starts inherits the pipe, so a driver's or a helper's line is
//     stamped when it reaches the file, and one written while the server stops, swaps or crashes is still written.
// A normal start leaves other destinations alone (a terminal or a pipe a test reads).
// An image swapped to inherits the relay as its standard error. It gathers its own stdio fragments before
// writing to the shared pipe. Only the relay stamps those lines.
// This protects the server's own short lines. Drivers still write independently. In particular,
// driver/scripted.cpp sends diagnostics, input echoes and the stderr step through unbuffered
// stderr. Those messages can be arbitrarily long, and neither stdio nor the shared pipe promises
// one atomic write for them. The relay cannot separate fragments that already interleaved.

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::server::logstamp {

// Milliseconds since 1970 in UTC: the clock a stamp is read from. The real one is systemWallMs; a test gives its own.
using WallClock = std::function<std::int64_t()>;
std::int64_t systemWallMs();

// The stamp's width, its trailing space included: "YYYY-MM-DDTHH:MM:SS.mmmZ ".
inline constexpr std::size_t kStampSize = 25;

// The stamp for `unixMs`, with its trailing space; a time before 1970 reads as 1970, one past year 9999 as its end.
std::string stamp(std::int64_t unixMs);

// Whether `line` starts with a stamp of this format (what a reader of server.log may rely on).
bool isStamped(std::string_view line);

// Puts a stamp at the start of each line of a stream of bytes, given in pieces: one bit of state, whether the next
// byte starts a line. A line given in several pieces gets one stamp, the time of its first piece.
class LineStamper {
public:
    std::string feed(std::string_view bytes, std::int64_t unixMs);
    bool atLineStart() const { return atStart_; }

private:
    bool atStart_ = true;
};

// Holds the start of a line until its end arrives. Two writers append to the file, this process and its relay.
// A line written in pieces could have the other's line put
// in the middle of it (CI, 2026-12-03: one fprintf of the server's reached the file as two writes, and a driver's line
// relayed between them was cut off from its stamp). A line longer than kMaxHeld goes out as it is, rather than be held
// without bound; `rest` gives what is held when the writing ends.
class WholeLines {
public:
    static constexpr std::size_t kMaxHeld = 64 * 1024;
    std::string take(std::string_view bytes);
    std::string rest();
    bool hasPartial() const { return !held_.empty(); }

private:
    std::string held_;
};

// Give each ready line (including its newline) to the writer in one request. A final fragment is a
// kMaxHeld spill or the tail at shutdown. A short write still needs a separate request for the suffix.
template<class Append>
bool appendLines(std::string_view ready, Append append) {
    while (!ready.empty()) {
        const auto end = ready.find('\n');
        const auto line = ready.substr(0, end == std::string_view::npos ? ready.size() : end + 1);
        if (!append(line)) return false;
        ready.remove_prefix(line.size());
    }
    return true;
}

// Called only after a swap. Keep ordinary terminal output and already installed file streams as they are.
void useInheritedRelay();

// A successful exec skips atexit. End each installed stream's partial line with a newline first.
void flushBeforeExec();

// What stampThisProcess did, for the process to log (a line, never a failed start).
struct Installed {
    bool stamped = false;   // this process's own lines are stamped
    bool relayed = false;   // descriptor 2 is the relay's pipe, so what this process starts is stamped too
    std::string note;       // why not, when the file is stamped and the relay could not start; empty otherwise
};

// Stamps this process's server.log as the top of this file says, when its standard error is a regular file.
// `relayCommand` is the start of the command line that runs this program in server mode (home.h serverCommand), to
// which `log-relay` is added. Call it first, while the process has one thread.
Installed stampThisProcess(const std::vector<std::string>& relayCommand, WallClock clock);

// Copies `in` to `out` until `in` ends, stamping each line from `clock`: the relay's whole work. 0 at the end of
// `in`; 1 when `in` cannot be read. A write that fails is dropped and the copying goes on, so a writer never blocks.
int relay(int in, int out, const WallClock& clock);

// `nexus-server log-relay`: relay(0, 1, systemWallMs), ignoring the signals a service manager sends its group.
int relayMain();

} // namespace nexus::server::logstamp
