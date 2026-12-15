// PORTS row 41 (v1 #1909): the seam the v2 port of server terminal mouse reports must provide for its acceptance test.
//
// The v2 home is A11 terminal tabs, with pointer input from core/window/ (core::interface::Input, pointer_* and
// scroll). At 2542e007f v2 has no server terminal tab, so nothing can stand behind this seam yet. The port defines
// make_row41_terminal() in its own code (for example in app/window/ next to the tab) and drives the real tab:
//   - its real input gate, the same one core::interface::Input reaches through application_module on_input;
//   - a fake link that records the sync actions the tab sends.
// The test supplies only cell positions. The adapter maps them to window points from the tab's own layout, as v1's test
// did with prTerminalCellExtent/prTerminalScreenOrigin, so a wrong cell conversion in the port cannot bless itself.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nexus::v1parity {

enum class Where : std::uint8_t {
    Cell,    // the centre of cell (column,row), 1-based, server grid
    Gutter,  // left of the first cell, in the command gutter, row 1
    Below,   // column 1, under the grid
    Beyond,  // right of and under the grid
    None,    // no position (cancel)
};

struct SentAction {
    std::string kind;          // "TerminalInput", "TerminalResize", ...
    std::uint64_t terminal = 0;
    std::string bytes;         // TerminalInput bytes, raw
};

class Row41Terminal {
public:
    virtual ~Row41Terminal() = default;
    // The server's state now holds one running terminal, id (7<<32)|1, 80x24, with TerminalView::modes = `modes`
    // (e.g. "1002,1006"), opened by another window and taken into this window's selected tab. Frames run until settled.
    virtual void serve(const std::string& modes) = 0;
    // One event through the window's real input gate. Returns whether the window took it.
    virtual bool press(std::uint32_t pointer, std::uint8_t button, Where where, int column, int row, bool shift) = 0;
    virtual bool move(std::uint32_t pointer, Where where, int column, int row) = 0;
    virtual bool release(std::uint32_t pointer, std::uint8_t button, Where where, int column, int row) = 0;
    virtual bool cancel(std::uint32_t pointer) = 0;
    virtual bool wheelUp(Where where, int column, int row) = 0;  // one line up (v1: delta.y = -1, line units)
    virtual void hide() = 0;            // the tab stops showing (v1: RemoteTerminals::update)
    virtual void disconnect() = 0;      // the link drops (v1: received(..., connected=false))
    virtual void reconnect() = 0;       // heard again, same state
    // Every action sent since the last call, in order, then clears them.
    virtual std::vector<SentAction> takeSent() = 0;
};

// Defined by the v2 port. Until then the test's weak default returns nullptr and the test fails with "v2 lacks it".
std::unique_ptr<Row41Terminal> make_row41_terminal();

}  // namespace nexus::v1parity
