// What the server's terminals are, apart from their processes: which exist, which run and which ended, and what each
// terminal action does to them. v1.0.80's src/server/terminal_book.h, carried. Pure logic: no OS, no time, no Prax, so
// that the decisions are unit-tested and the model's trace check drives this very code (models/AppTerminals.tla,
// tests/terminals_walk.cpp). terminal_shells.h runs the processes and the screens, and does only what an effect says.
//
// The lifecycle: a create makes a terminal, Running; its shell's end makes it Ended, with how it ended; a close
// removes it, ending its shell if it runs, unless the close asks for it to be kept. Input goes only to a Running
// terminal. A link that comes or goes changes
// nothing here: a terminal no window shows keeps running. A server that starts again starts a book of a new epoch,
// which holds none of the old run's terminals and never mints their ids.
//
// Undo close (v1.0.80's src/terminal_undo.h, whose list was the window's, as its shells were): a close may ask that a
// running shell be kept, shown to no window, for so many seconds, with at most so many kept; a reopen shows the newest
// kept again as it is now. One whose time is past, or that is the oldest past the most, or whose shell ends, goes as a
// close would have ended it. Time is the caller's argument.
//
// Only the server's owner gets a shell: an action from a link that is not the owner's is refused whole. Whether a link
// is the owner's comes from how it was made (the transport), never from what it sends.
//
// v1.0.80's server ran at most 16 terminals, while its desktop window, whose terminals these now are, had no such
// bound; v2 adds no count bound (COMMON.md rule 8), so this one is not carried.
#pragma once

#include "terminal_view.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace nexus::app::terminals {

enum class ActionKind : std::uint8_t { Create = 1, Input = 2, Resize = 3, Close = 4, Reopen = 5 };

struct TerminalAction {
    ActionKind kind = ActionKind::Create;
    TerminalId terminal = 0;        // Input, Resize, Close
    std::uint32_t columns = 0;      // Create, Resize: 0 for the default, or for what it was
    std::uint32_t rows = 0;
    std::string opener;             // Create, Reopen: the window's token for it, by which its tab finds the terminal
    std::string directory;          // Create: where its shell starts (empty: the home directory)
    InputBytes input;               // Input
    std::uint32_t keep_seconds = 0; // Close: how long its shell is kept for a reopen; 0 ends it at once
    std::uint32_t keep_most = 0;    // Close: how many are kept at most, this one included; 0 ends it at once
};

// What the host is to do for an action the book took.
struct TerminalEffect {
    enum class Kind : std::uint8_t { None, Spawn, Write, Resize, Close };
    Kind kind = Kind::None;
    TerminalId id = 0;
    std::uint32_t columns = 0;      // Spawn and Resize: its screen
    std::uint32_t rows = 0;
    std::string opener;             // Spawn
    std::string directory;          // Spawn
    InputBytes input;               // Write, taken out of the action
};

// Why an action was refused: codes, which the window words.
inline constexpr const char* kNotOwner = "not-owner";       // the link was not made by the server's owner
inline constexpr const char* kNoTerminal = "no-terminal";   // closed, or never made
inline constexpr const char* kRestarted = "restarted";      // it ended with an earlier run of the server
inline constexpr const char* kShellEnded = "ended";
inline constexpr const char* kInputTooLong = "too-long";
inline constexpr const char* kRunFull = "run-full";         // 2^32 terminals made in one run
inline constexpr const char* kNoneKept = "none-kept";       // a reopen, with no closed terminal kept
inline constexpr const char* kNoHost = "no-host";           // the server could not start what runs its shells

struct TerminalOutcome {
    std::string refused;            // empty: taken; else why, one of the codes below
    TerminalEffect effect;
    std::vector<TerminalId> ends;   // kept terminals that go with it: each to be closed
};

// The screen a create gets when it names none.
inline constexpr std::uint32_t kDefaultTerminalColumns = 80;
inline constexpr std::uint32_t kDefaultTerminalRows = 24;

class TerminalBook {
public:
    enum class State : std::uint8_t { Running, Ended };
    struct Entry {
        State state = State::Running;
        std::uint32_t columns = 0;
        std::uint32_t rows = 0;
        std::string ended;          // with Ended: how its shell ended (TerminalView::ended), never empty
        bool kept = false;          // closed, its shell running still: shown to no window
        std::string reopened_as;    // the opener of its last reopen; empty for none
    };

    // `epoch`: this run of the server's, nonzero (new_epoch).
    explicit TerminalBook(std::uint32_t epoch);

    std::uint32_t epoch() const { return epoch_; }

    // Decides one action from a link, `owner` when it is the server's owner's. Takes the input out of `action`.
    TerminalOutcome apply(TerminalAction& action, bool owner, std::uint64_t now_ms);

    // The kept terminals whose time is past, no longer held: each to be closed.
    std::vector<TerminalId> expire(std::uint64_t now_ms);

    // A shell that ended, or one that could not start (`how` says why), makes its terminal Ended; nothing for a
    // terminal the book no longer holds (closed meanwhile). True when it was kept, and so goes: it is to be closed.
    bool ended(TerminalId id, std::string how);

    const std::map<TerminalId, Entry>& terminals() const { return terminals_; }
    const Entry* find(TerminalId id) const;

private:
    std::uint32_t epoch_;
    std::uint32_t next_ = 1;
    struct Kept { TerminalId id = 0; std::uint64_t until_ms = 0; };
    void drop_kept(std::size_t at, std::vector<TerminalId>& ends);
    std::map<TerminalId, Entry> terminals_;
    std::vector<Kept> kept_;        // in the order closed, the newest last
};

// How a shell ended, as TerminalView::ended says it: "exit N" or "signal N".
[[nodiscard]] std::string ended_code(bool signaled, int code);

// An epoch for a run of the server: nonzero, from the system's random source.
[[nodiscard]] std::uint32_t new_epoch();

}  // namespace nexus::app::terminals
