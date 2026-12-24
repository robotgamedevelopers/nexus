// The server terminals' emulator (vterm/vterm_screen.cpp) as the server loads it: the module inside the application
// module, a private copy of it loaded. v1.0.80's tests/server/terminals_test.cpp "rows", carried, and what the host
// reads beside the rows.
#include "terminal_view.h"
#include "vterm/vterm_module.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

namespace {

using namespace nexus::app::terminals;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

struct Vterm {
    std::unique_ptr<TerminalScreen> s;
    explicit Vterm(std::uint32_t columns = 20, std::uint32_t rows = 4) {
        std::string why;
        s = vterm_screens()(columns, rows, why);
        if (!s) {
            std::fprintf(stderr, "no screen: %s\n", why.c_str());
            std::exit(1);
        }
    }
    void write(const std::string& b) { s->write(b.data(), b.size()); }
};

void test_rows() {
    Vterm t;
    t.write("plain   ");
    CHECK(t.s->row(0) == "plain");     // trailing blanks with the default pen left out
    CHECK(t.s->row(1).empty());
    t.write("\r\n\x1b[1;31mred\x1b[0m \x1b[38;2;1;2;3;48;5;200mrgb\x1b[0m");
    const std::string row = t.s->row(1);
    CHECK(row == "\x1b[0;1;31mred\x1b[0m \x1b[0;38;2;1;2;3;48;5;200mrgb\x1b[0m");
    CHECK(clean_row(row));
    // A background colour past the text is kept (the cells are not blank).
    t.write("\r\n\x1b[44m  \x1b[0m");
    CHECK(t.s->row(2) == "\x1b[0;44m  \x1b[0m");
    // A wide cluster once, its tail nothing; a combining mark with its base.
    Vterm w;
    w.write("\xe4\xb8\xad" "e\xcc\x81");
    CHECK(w.s->row(0) == "\xe4\xb8\xad" "e\xcc\x81");
    // Controls never reach a row: lib/vterm acts on them, and paintRow writes what is on the screen.
    Vterm c;
    c.write("a\x07" "b\x1b]0;t\x07" "c");
    CHECK(c.s->row(0) == "abc");
    CHECK(clean_row(c.s->row(0)));
    // Underline styles and other attributes.
    Vterm u;
    u.write("\x1b[4:3;3;9;53mx");
    CHECK(u.s->row(0) == "\x1b[0;3;4:3;9;53mx\x1b[0m");
}

void test_facts() {
    Vterm t;
    const auto first = t.s->revision();
    const auto row0 = t.s->row_revision(0), row1 = t.s->row_revision(1);
    t.write("ab\x1b]2;a title\x07");
    CHECK(t.s->revision() != first && t.s->row_revision(0) != row0 && t.s->row_revision(1) == row1);
    CHECK(t.s->title() == "a title");
    CHECK(t.s->cursor().column == 2 && t.s->cursor().row == 0 && t.s->cursor().visible);
    t.write("\x1b[?25l\x1b[2;3H");
    CHECK(t.s->cursor().column == 2 && t.s->cursor().row == 1 && !t.s->cursor().visible);
    std::string answer;
    t.write("\x1b[6n");
    t.s->take_answer(answer);
    CHECK(answer == "\x1b[2;3R");
    t.s->take_answer(answer);
    CHECK(answer == "\x1b[2;3R");     // taken once
    t.s->resize(10, 6);
    CHECK(t.s->extent().columns == 10 && t.s->extent().rows == 6);
    CHECK(t.s->row(0) == "ab" && t.s->row(5).empty());
    // A window's emulator painted from these rows shows them: the round trip the link relies on.
    Vterm from(12, 3), to(12, 3);
    from.write("plain \x1b[1;32mgreen\x1b[0m\r\n\x1b[7m\xe4\xb8\xad\x1b[0m wide\r\n\x1b[4:3;58;5;9mcurly\x1b[0m");
    auto v = std::make_shared<TerminalView>();
    v->columns = 12;
    v->rows = 3;
    v->cursor_column = from.s->cursor().column;
    v->cursor_row = from.s->cursor().row;
    for (std::uint32_t r = 0; r < 3; ++r) v->lines.push_back(std::make_shared<const std::string>(from.s->row(r)));
    to.write(paint_terminal(nullptr, *v, 12, 3));
    for (std::uint32_t r = 0; r < 3; ++r) CHECK(to.s->row(r) == from.s->row(r) && !to.s->row(r).empty());
    CHECK(to.s->cursor().column == from.s->cursor().column && to.s->cursor().row == from.s->cursor().row);
}

}  // namespace

int main() {
    test_rows();
    test_facts();
    if (failures != 0) return 1;
    std::printf("app_terminals_vterm_test: ok\n");
    return 0;
}
