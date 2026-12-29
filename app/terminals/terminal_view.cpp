#include "terminal_view.h"

#include <algorithm>
#include <iterator>

namespace nexus::app::terminals {

bool TerminalView::operator==(const TerminalView& x) const {
    if (id != x.id || opener != x.opener || title != x.title || directory != x.directory || columns != x.columns || rows != x.rows ||
            cursor_column != x.cursor_column || cursor_row != x.cursor_row || cursor_hidden != x.cursor_hidden ||
            modes != x.modes || ended != x.ended || lines.size() != x.lines.size() || alternate != x.alternate ||
            history_first != x.history_first || history_size() != x.history_size()) {
        return false;
    }
    const auto same = [](const LineRef& a, const LineRef& b) { return a == b || *a == *b; };
    return std::equal(lines.begin(), lines.end(), x.lines.begin(), same) &&
        (history == x.history || history_size() == 0 ||
         std::equal(history->begin(), history->end(), x.history->begin(), same));
}

std::uint64_t common_history(const TerminalView& a, const TerminalView& b) {
    if (a.history == b.history && a.history_first == b.history_first) return a.history_end();
    const std::uint64_t first = std::max(a.history_first, b.history_first);
    std::uint64_t end = std::min(a.history_end(), b.history_end());
    // Lines are only ever taken from the end (a taller screen takes some back) and put there, so the first pair that is
    // the same from the end up is where the histories part.
    while (end > first && (*a.history)[end - a.history_first - 1] != (*b.history)[end - b.history_first - 1]) --end;
    return std::max(end, first);
}

bool is_input_mode(std::uint32_t mode) {
    return std::find(std::begin(kInputModes), std::end(kInputModes), mode) != std::end(kInputModes);
}

bool parse_modes(std::string_view text, std::vector<std::uint32_t>& out) {
    out.clear();
    if (text.empty()) {
        return true;
    }
    std::uint32_t value = 0;
    bool digits = false;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == ',') {
            if (!digits || !is_input_mode(value) || (!out.empty() && out.back() >= value)) {
                out.clear();
                return false;
            }
            out.push_back(value);
            value = 0;
            digits = false;
        } else if (text[i] >= '0' && text[i] <= '9' && value < 100000) {
            value = value * 10 + std::uint32_t(text[i] - '0');
            digits = true;
        } else {
            out.clear();
            return false;
        }
    }
    return true;
}

TerminalFate terminal_fate(TerminalId id, std::uint32_t held_epoch, std::uint32_t epoch,
                          const std::vector<TerminalRef>& terminals) {
    for (const TerminalRef& t : terminals) {
        if (t->id == id) {
            return t->ended.empty() ? TerminalFate::Running : TerminalFate::Ended;
        }
    }
    // Not in the state: closed in this run of the server, or lost with the run that held it.
    return held_epoch != epoch ? TerminalFate::Restarted : TerminalFate::Closed;
}

namespace {

void number(std::string& out, std::uint32_t n) {
    out += std::to_string(n);
}

void move_to(std::string& out, std::uint32_t row, std::uint32_t column) {
    out += "\x1b[";
    number(out, row + 1);
    out += ';';
    number(out, column + 1);
    out += 'H';
}

} // namespace

bool clean_row(std::string_view text) {
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c == 0x1b) {
            if (i + 1 >= text.size() || text[i + 1] != '[') {
                return false;
            }
            std::size_t k = i + 2;
            while (k < text.size() && ((text[k] >= '0' && text[k] <= '9') || text[k] == ';' || text[k] == ':')) {
                ++k;
            }
            if (k >= text.size() || text[k] != 'm') {
                return false;
            }
            i = k;
            continue;
        }
        // C0 controls, DEL and the C1 controls' UTF-8 form (U+0080 to U+009F: C2 80 to C2 9F) are refused.
        if (c < 0x20 || c == 0x7f) {
            return false;
        }
        if (c == 0xc2 && i + 1 < text.size() && static_cast<unsigned char>(text[i + 1]) < 0xa0) {
            return false;
        }
    }
    return true;
}

std::string paint_terminal(const TerminalView* held, const TerminalView& now, std::uint32_t columns,
                          std::uint32_t rows, std::uint32_t most_history) {
    std::string out;
    // The emulator's scrollback only ever grows, and drops its oldest past the same most as the server's: anything else
    // (lines taken back, a history cleared or wrapped anew, one that changed behind the alternate screen) is painted afresh.
    const bool whole = held == nullptr || held->columns != now.columns || held->rows != now.rows ||
        held->lines.size() != now.lines.size() || common_history(*held, now) != held->history_end() ||
        (held->history_first < now.history_first && now.history_size() < most_history) ||
        (held->alternate && now.history_end() != held->history_end());
    // A change of screen alone: the emulator's own other screen, whose scrollback stays.
    const bool switched = !whole && held->alternate != now.alternate;
    if (whole) {
        out += "\x1b[?1049l\x1b[?7l\x1b[0m\x1b[H\x1b[2J\x1b[3J";
    }
    // Each line that left the screen is written on the top row, then scrolled off it.
    const std::uint64_t from = whole ? now.history_first : held->history_end();
    const bool scrolled = now.history_end() > from;
    for (std::uint64_t n = from; n < now.history_end(); ++n) {
        const LineRef& line = (*now.history)[n - now.history_first];
        out += "\x1b[H\x1b[2K";
        if (clean_row(*line)) {
            out += *line;
        }
        out += "\x1b[0m";
        move_to(out, rows > 0 ? rows - 1 : 0, 0);
        out += '\n';
    }
    if (switched && !now.alternate) out += "\x1b[?1049l";
    if ((whole || switched) && now.alternate) out += "\x1b[?1049h\x1b[H\x1b[2J";
    const std::size_t shown = std::min<std::size_t>(now.lines.size(), rows);
    for (std::size_t i = 0; i < shown; ++i) {
        const LineRef& line = now.lines[i];
        if (!whole && !scrolled && !switched && (held->lines[i] == line || *held->lines[i] == *line)) {
            continue;
        }
        move_to(out, std::uint32_t(i), 0);
        out += "\x1b[0m\x1b[2K";
        if (clean_row(*line)) {
            out += *line;
        }
        out += "\x1b[0m";
    }
    std::vector<std::uint32_t> before;
    std::vector<std::uint32_t> after;
    if (whole || held == nullptr || !parse_modes(held->modes, before)) {
        before.clear();
    }
    if (!parse_modes(now.modes, after)) {
        after.clear();
    }
    for (std::uint32_t mode : kInputModes) {
        const bool was = std::find(before.begin(), before.end(), mode) != before.end();
        const bool is = std::find(after.begin(), after.end(), mode) != after.end();
        if (was != is || whole) {
            out += "\x1b[?";
            number(out, mode);
            out += is ? 'h' : 'l';
        }
    }
    if (columns > 0 && rows > 0) {
        move_to(out, std::min(now.cursor_row, rows - 1), std::min(now.cursor_column, columns - 1));
    }
    out += now.cursor_hidden || !now.ended.empty() ? "\x1b[?25l" : "\x1b[?25h";
    return out;
}

void wipe(InputBytes& b) noexcept {
    volatile std::uint8_t* p = b.data();
    for (std::size_t i = 0; i < b.size(); ++i) p[i] = 0;
    b.clear();
}

}  // namespace nexus::app::terminals
