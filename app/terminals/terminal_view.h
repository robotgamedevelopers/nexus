// A server terminal as a window holds it, and how a window paints it (roadmap row 4.19): v1.0.80's
// src/sync/terminal_state.h and src/sync/terminal_paint.h, carried.
//
// What crosses the link is the terminal's screen as the server's own terminal emulator holds it, never the shell's
// byte stream: each row as text with the SGR sequences of its colours (TerminalView::lines), the cursor, the title, and
// the input modes the program set, which the window's keys must follow. A window that links again, or a second window,
// is sent the screen as it is now, whole, and from then on only the rows that changed (terminal_link.h).
//
// Pure logic and data: no OS, no Prax, no time.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::terminals {

// A terminal's id: minted by the server (TerminalBook), nonzero, never reused. Its high 32 bits are the epoch of the
// run of the server that made it, so an id of an earlier run never names a terminal of this one.
using TerminalId = std::uint64_t;

using LineRef = std::shared_ptr<const std::string>;

// v1.0.80's bounds of a terminal's screen, and of the input one action carries (a paste of more is several, in order).
inline constexpr std::uint32_t kMaxTerminalColumns = 500;
inline constexpr std::uint32_t kMaxTerminalRows = 300;
inline constexpr std::size_t kMaxTerminalInput = 64u * 1024u;
// The lines a terminal keeps after they left its screen: v1.0.80's desktop terminals' (Prax's
// kPrTerminalScrollbackDefault).
inline constexpr std::uint32_t kMaxTerminalHistory = 10000;

// The lines that left the top of the screen, oldest first. Each has a number that stays its own while it is kept; the
// first's is TerminalView::history_first.
using HistoryRef = std::shared_ptr<const std::vector<LineRef>>;

struct TerminalView {
    TerminalId id = 0;
    std::string opener;             // the token of the create that made it
    std::string title;              // where its ssh goes, else what its program set, else its name
    std::string directory;          // where its foreground program works; empty: not known
    std::uint32_t columns = 0;
    std::uint32_t rows = 0;
    std::uint32_t cursor_column = 0;
    std::uint32_t cursor_row = 0;
    bool cursor_hidden = false;
    std::string modes;              // the input modes set, as DEC private mode numbers in ascending order: "1,2004"
    std::string ended;              // empty while its shell runs; else how it ended, a code the window words:
                                    // "exit 3", "signal 9", or "failed <why>" for a shell that never started
    std::vector<LineRef> lines;     // `rows` of them, each painted text, shared between states
    bool alternate = false;         // the program shows the alternate screen, which has no history of its own
    std::uint64_t history_first = 0;
    HistoryRef history;             // null: none

    std::size_t history_size() const { return history ? history->size() : 0; }
    std::uint64_t history_end() const { return history_first + history_size(); }

    bool operator==(const TerminalView& o) const;
    bool operator!=(const TerminalView& o) const { return !(*this == o); }
};

using TerminalRef = std::shared_ptr<const TerminalView>;

// The input modes a window's keys follow, of all those a program can set: cursor keys (1), the numeric keypad (66,
// which the server also reads from ESC = and ESC >), the mouse reports (1000, 1002, 1003, 1006), focus reports (1004)
// and bracketed paste (2004).
inline constexpr std::uint32_t kInputModes[] = {1, 66, 1000, 1002, 1003, 1004, 1006, 2004};
[[nodiscard]] bool is_input_mode(std::uint32_t mode);

// The modes of `text` ("1,2004") as numbers; false if it is not ascending input mode numbers joined by commas.
[[nodiscard]] bool parse_modes(std::string_view text, std::vector<std::uint32_t>& out);

// What became of a terminal a window's tab showed, by what the window now holds: it runs; its shell ended (the tab says
// how); the server's run that held it ended (a restart); or it was closed, by this window or another, and the tab goes.
enum class TerminalFate : std::uint8_t { Running, Ended, Restarted, Closed };

// The fate of terminal `id`, held under `held_epoch`, in a state whose terminals are `terminals` under `epoch`.
[[nodiscard]] TerminalFate terminal_fate(TerminalId id, std::uint32_t held_epoch, std::uint32_t epoch,
                                         const std::vector<TerminalRef>& terminals);

[[nodiscard]] inline std::uint32_t epoch_of(TerminalId id) { return static_cast<std::uint32_t>(id >> 32); }

// True if `text` is a row as the server paints it: printable UTF-8 and SGR sequences (ESC [ digits ; : m) only.
[[nodiscard]] bool clean_row(std::string_view text);

// The number up to which the histories of `a` and `b` are the same lines: every line both hold below it is the same one,
// and it is at least the later first's.
[[nodiscard]] std::uint64_t common_history(const TerminalView& a, const TerminalView& b);

// The bytes that turn an emulator of `columns` by `rows` showing `held` (null: never painted, or painted at another
// size) into one showing `now`: the lines that left the screen, which go to the emulator's own scrollback; the rows that
// changed; the input modes that changed; then the cursor. Safe in an
// emulator the window owns: autowrap goes off first, so a row wider than the screen is cut and not wrapped; no mode but
// the input modes and the alternate screen is ever set; and a row holding any control but SGR (clean_row) is dropped rather than written.
// `most_history`: the lines the emulator keeps, as the server does.
[[nodiscard]] std::string paint_terminal(const TerminalView* held, const TerminalView& now, std::uint32_t columns,
                                         std::uint32_t rows, std::uint32_t most_history = kMaxTerminalHistory);

// What is typed: bytes whose moves leave no copy behind, as a short std::string's would.
using InputBytes = std::vector<std::uint8_t>;

// Overwrites `b`, then empties it. The terminals' own queues wipe what is typed as it goes on; the transport's buffers,
// which carry everything else too, are not theirs to wipe.
void wipe(InputBytes& b) noexcept;

}  // namespace nexus::app::terminals
