// The server terminal's screen over Prax's lib/vterm (terminal_screen.h): v1.0.80's src/server/terminal_host.cpp and
// src/server/terminal_screen.cpp, their halves that read the emulator, carried.
#include "../terminal_screen.h"
#include "../terminal_view.h"

#include "pr/vterm.h"

#include <algorithm>
#include <cstring>
#include <string>

namespace nexus::app::terminals {
namespace {

void appendUtf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x20 || (cp >= 0x7f && cp < 0xa0) || (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) {
        cp = 0xfffd;
    }
    if (cp < 0x80) {
        out += char(cp);
    } else if (cp < 0x800) {
        out += char(0xc0 | (cp >> 6));
        out += char(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
        out += char(0xe0 | (cp >> 12));
        out += char(0x80 | ((cp >> 6) & 0x3f));
        out += char(0x80 | (cp & 0x3f));
    } else {
        out += char(0xf0 | (cp >> 18));
        out += char(0x80 | ((cp >> 12) & 0x3f));
        out += char(0x80 | ((cp >> 6) & 0x3f));
        out += char(0x80 | (cp & 0x3f));
    }
}

// The pen of a cell: everything but its text.
struct Pen {
    PrVtermCellFlags flags = 0;
    std::uint32_t underline = 0;
    PrVtermColor foreground{};
    PrVtermColor background{};
    PrVtermColor underlineColor{};

    bool operator==(const Pen& x) const {
        return flags == x.flags && underline == x.underline &&
            std::memcmp(&foreground, &x.foreground, sizeof foreground) == 0 &&
            std::memcmp(&background, &x.background, sizeof background) == 0 &&
            std::memcmp(&underlineColor, &x.underlineColor, sizeof underlineColor) == 0;
    }
};

constexpr PrVtermCellFlags kStyleFlags = PrVtermCellFlags(~PrVtermCellFlag_WidePlacement);

Pen penOf(const PrVtermCell& c) {
    return Pen{PrVtermCellFlags(c.flags & kStyleFlags), c.underline, c.foreground, c.background, c.underlineColor};
}

// A colour's SGR parameters: `base` 30 (foreground), 40 (background) or 0 (underline colour, 58 only).
void color(std::string& out, const PrVtermColor& c, int base) {
    if (c.kind == PrVtermColorKind_Palette) {
        const unsigned i = prVtermColorIndex(c);
        if (base != 0 && i < 8) {
            out += ';' + std::to_string(base + int(i));
        } else if (base != 0 && i < 16) {
            out += ';' + std::to_string(base + 60 + int(i) - 8);
        } else {
            out += ';' + std::to_string(base == 0 ? 58 : base + 8) + ";5;" + std::to_string(i);
        }
    } else if (c.kind == PrVtermColorKind_Rgb) {
        out += ';' + std::to_string(base == 0 ? 58 : base + 8) + ";2;" + std::to_string(c.red) + ';' +
            std::to_string(c.green) + ';' + std::to_string(c.blue);
    }
}

void sgr(std::string& out, const Pen& p) {
    out += "\x1b[0";
    if (p.flags & PrVtermCellFlag_Bold) out += ";1";
    if (p.flags & PrVtermCellFlag_Faint) out += ";2";
    if (p.flags & PrVtermCellFlag_Italic) out += ";3";
    if (p.underline == PrVtermUnderline_Single) out += ";4";
    else if (p.underline != PrVtermUnderline_None) out += ";4:" + std::to_string(p.underline);
    if (p.flags & PrVtermCellFlag_Blink) out += ";5";
    if (p.flags & PrVtermCellFlag_Inverse) out += ";7";
    if (p.flags & PrVtermCellFlag_Invisible) out += ";8";
    if (p.flags & PrVtermCellFlag_Strikethrough) out += ";9";
    if (p.flags & PrVtermCellFlag_Overline) out += ";53";
    color(out, p.foreground, 30);
    color(out, p.background, 40);
    color(out, p.underlineColor, 0);
    out += 'm';
}

bool blank(const PrVtermCell& c) {
    return (c.codePoint == 0 || c.codePoint == ' ') && c.clusterCount == 0 && penOf(c) == Pen{};
}

std::string paint_line(const PrVterm* vterm, std::uint32_t index) {
    const PrUVec2 extent = prVtermExtent(vterm);
    const PrVtermLine line = prVtermLine(vterm, index);
    std::uint32_t count = std::min(line.cellCount, extent.x);
    while (count > 0 && blank(line.cells[count - 1])) {
        --count;
    }
    std::string out;
    Pen pen;
    for (std::uint32_t i = 0; i < count; ++i) {
        const PrVtermCell& c = line.cells[i];
        if (c.flags & (PrVtermCellFlag_WideTail | PrVtermCellFlag_WideSpacer)) {
            continue;
        }
        const Pen p = penOf(c);
        if (!(p == pen)) {
            sgr(out, p);
            pen = p;
        }
        appendUtf8(out, c.codePoint == 0 ? ' ' : c.codePoint);
        for (std::uint32_t k = 0; k < c.clusterCount && line.codePoints != nullptr; ++k) {
            appendUtf8(out, line.codePoints[c.clusterStart + k]);
        }
    }
    if (!(pen == Pen{})) {
        out += "\x1b[0m";
    }
    return out;
}

class VtermScreen final : public TerminalScreen {
public:
    VtermScreen(std::uint32_t columns, std::uint32_t rows) {
        PrVtermDesc desc{};
        desc.extent = PrUVec2{columns, rows};
        desc.scrollback = kMaxTerminalHistory;
        vterm_ = prVtermCreate(&desc);
    }
    ~VtermScreen() override { prVtermDestroy(vterm_); }
    VtermScreen(const VtermScreen&) = delete;
    VtermScreen& operator=(const VtermScreen&) = delete;

    void write(const char* data, std::size_t size) override {
        prVtermWrite(vterm_, PrByteView{reinterpret_cast<const std::uint8_t*>(data), size});
        (void)prVtermTakeEvents(vterm_);
    }
    void resize(std::uint32_t columns, std::uint32_t rows) override {
        prVtermResize(vterm_, PrUVec2{columns, rows});
    }
    void take_answer(std::string& out) override {
        const PrByteView answer = prVtermOutput(vterm_);
        if (answer.size == 0) return;
        out.append(reinterpret_cast<const char*>(answer.data), answer.size);
        prVtermOutputConsume(vterm_, answer.size);
    }
    std::uint64_t revision() const override { return prVtermRevision(vterm_); }
    Extent extent() const override {
        const PrUVec2 e = prVtermExtent(vterm_);
        return {e.x, e.y};
    }
    Cursor cursor() const override {
        const PrVtermCursor c = prVtermCursor(vterm_);
        return {c.position.x, c.position.y, c.visible};
    }
    std::string title() const override {
        const PrStringView t = prVtermTitle(vterm_);
        return t.data != nullptr ? std::string(t.data, t.size) : std::string();
    }
    std::string directory_url() const override {
        const PrStringView url = prVtermWorkingDirectory(vterm_);
        return url.data != nullptr ? std::string(url.data, url.size) : std::string();
    }
    std::uint64_t row_revision(std::uint32_t row) const override {
        return prVtermLine(vterm_, prVtermScrollbackCount(vterm_) + row).revision;
    }
    std::string row(std::uint32_t row) const override {
        return row < prVtermExtent(vterm_).y ? paint_line(vterm_, prVtermScrollbackCount(vterm_) + row) : std::string();
    }
    bool alternate() const override { return (prVtermModes(vterm_) & PrVtermModeFlag_AlternateScreen) != 0; }
    History history() const override { return {prVtermScrollbackDropped(vterm_), prVtermScrollbackCount(vterm_)}; }
    std::uint64_t history_revision(std::uint32_t index) const override { return prVtermLine(vterm_, index).revision; }
    std::string history_row(std::uint32_t index) const override { return paint_line(vterm_, index); }

private:
    PrVterm* vterm_ = nullptr;
};

}  // namespace
}  // namespace nexus::app::terminals

extern "C" __attribute__((visibility("default"))) nexus::app::terminals::TerminalScreen* nexus_terminal_screen_create(
    std::uint32_t columns, std::uint32_t rows) {
    return new nexus::app::terminals::VtermScreen(columns, rows);
}
