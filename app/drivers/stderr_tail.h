#pragma once

// A vendor program's standard error (row 2.12, the stderr part).
//
// v1.0.80 kept a harness's stderr two ways. The RPC driver gave each harness process a pipe of its own, drained so the
// harness never blocks on a full pipe, and kept its last TAIL_LINES (64) lines, each read with a 64 KiB line limit
// (drivers/rpc/nexus_rpc/reach.py, class Tail); when the harness ended its stream, the turn's cause quoted the last
// three non-blank lines, redacted, cut from the left to STDERR_SAID (240) characters at a space, as
// `its stderr ends "..."` (driver.py, harness_ended). Claude Code's stderr went, line by line, to the server's log
// (drivers/claude/src/wall.ts spawnWithToken, through the driver's own stderr to server.log).
//
// v2 does both for every harness: the process host gives the vendor its own stderr pipe and drains it without
// blocking (process_posix.cpp), cut into lines by the stdout reader's splitter (proto::LineReader) with v1's 64 KiB
// limit; each line goes through the session's stream redactor before anything keeps or writes it; then to the log,
// and into a tail of v1's 64 lines per process that the driver-exit cause quotes as v1 did.

#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace nexus::app::drivers {

class TurnStreamRedactor;

// v1.0.80's bounds, each named where v1 has it.
// reach.py Tail.open: asyncio.StreamReader(limit=65536), the longest stderr line read.
inline constexpr std::size_t kMaxStderrLineBytes = 64u * 1024u;
// reach.py TAIL_LINES: the stderr lines kept per harness process.
inline constexpr std::size_t kStderrTailLines = 64;
// driver.py harness_ended: the last three non-blank lines are quoted ...
inline constexpr std::size_t kStderrSaidLines = 3;
// ... in at most STDERR_SAID characters (code points, as Python's len counts them).
inline constexpr std::size_t kStderrSaidChars = 240;

// One driver process's stderr after the reader: redacted, then logged and kept. A new process gets a new one, as v1's
// Tail is per harness process; the log keeps every line across restarts.
class StderrTail {
public:
    using Emit = std::function<void(std::string_view redacted_line)>;

    // `kept`: the redacted lines of the same process kept by a manager before a handover (DriverContinuation).
    explicit StderrTail(std::unique_ptr<TurnStreamRedactor> redactor, std::deque<std::string> kept = {});
    ~StderrTail();
    StderrTail(const StderrTail&) = delete;
    StderrTail& operator=(const StderrTail&) = delete;

    // One raw line (no newline) from the reader. It goes through the redactor as part of one stream, so a secret the
    // redactor holds back for (a PEM block over several lines) is matched whole; each redacted line that comes out
    // whole is given to emit and kept. Blank lines are neither.
    void add_line(std::string_view raw_line, const Emit& emit);
    // The process is gone: what the redactor still holds comes out, redacted.
    void finish(const Emit& emit);

    const std::deque<std::string>& lines() const { return lines_; }
    std::deque<std::string> take_lines() { return std::move(lines_); }
    // Whether the redactor still holds input it has not given back (a PEM block, a run that may start a registered
    // secret) or a redacted line has not ended yet: the stream cannot then move to another redactor (a handover).
    bool holding() const;
    // What v1's cause quotes: the last kStderrSaidLines lines joined by " | ", runs of white space made one space, and
    // when longer than kStderrSaidChars code points, its end only: the last kStderrSaidChars - 1, cut from the left
    // at a space, after "\u2026". Empty with none.
    std::string said() const;

private:
    void take(std::string_view redacted, const Emit& emit);

    std::unique_ptr<TurnStreamRedactor> redactor_;
    std::string pending_;
    std::deque<std::string> lines_;
    bool finished_ = false;
};

} // namespace nexus::app::drivers
