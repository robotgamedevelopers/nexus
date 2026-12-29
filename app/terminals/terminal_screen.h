// The emulator that holds one server terminal's screen, as the terminal's host sees it (terminal_shells.h). The one in
// production is Prax's lib/vterm (vterm/vterm_screen.cpp), as in v1.0.80; the server's own code holds no Prax and none
// of its libraries, so it reaches the emulator through this interface (vterm/vterm_module.h). Tests give a fake.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace nexus::app::terminals {

class TerminalScreen {
public:
    struct Extent { std::uint32_t columns = 0, rows = 0; };
    struct Cursor { std::uint32_t column = 0, row = 0; bool visible = true; };

    virtual ~TerminalScreen() = default;
    // The program's output, applied to the screen. A sequence cut at its end continues in the next write.
    virtual void write(const char* data, std::size_t size) = 0;
    virtual void resize(std::uint32_t columns, std::uint32_t rows) = 0;
    // The emulator's answers to the program (a cursor report, a device attributes reply), appended to `out`.
    virtual void take_answer(std::string& out) = 0;
    // Grows whenever anything the screen shows changes.
    virtual std::uint64_t revision() const = 0;
    virtual Extent extent() const = 0;
    virtual Cursor cursor() const = 0;
    virtual std::string title() const = 0;
    // The directory the program last said it works in (OSC 7), as the file URL it gave; empty: none.
    virtual std::string directory_url() const { return {}; }
    // Changes whenever row `row` (0 is the top) does; no two contents of any row share one.
    virtual std::uint64_t row_revision(std::uint32_t row) const = 0;
    // Row `row` as text with SGR sequences from the default pen (terminal_view.h clean_row).
    virtual std::string row(std::uint32_t row) const = 0;
    // Whether the program shows the alternate screen.
    virtual bool alternate() const { return false; }
    // The lines that left the top of the screen and are kept (at most kMaxTerminalHistory): the number of the first,
    // which grows as the oldest go, and how many. A line keeps its number and its revision while it is kept.
    struct History { std::uint64_t first = 0; std::uint32_t count = 0; };
    virtual History history() const { return {}; }
    // The revision and the text of kept line `index` (0 is the oldest).
    virtual std::uint64_t history_revision(std::uint32_t index) const { (void)index; return 0; }
    virtual std::string history_row(std::uint32_t index) const { (void)index; return {}; }
};

// Makes a screen; null with the reason in `error` when this server has none.
using ScreenFactory = std::function<std::unique_ptr<TerminalScreen>(std::uint32_t columns, std::uint32_t rows,
                                                                    std::string& error)>;

}  // namespace nexus::app::terminals
