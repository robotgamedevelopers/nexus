// v1.0.80's tests/window/test_reply_orphan.cpp, its cases unchanged, over the code carried into v2.
// A reply paragraph whose greedy wrap leaves one short word on the last line must not after the fix.
// A paragraph whose last line is already more than one word stays on the greedy breaks.
// Measure is the byte count, so the widths below are character columns.

#include "elements/reply_orphan.h"

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace {

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

float bytes(std::string_view text) { return float(text.size()); }

std::vector<std::string_view> linesAfter(std::string_view text, float width, std::size_t at) {
    if (at == std::string_view::npos || at > text.size()) return nexus::app::window_prax::reply_greedy_lines(text, width, bytes);
    auto lines = nexus::app::window_prax::reply_greedy_lines(text.substr(0, at), width, bytes);
    auto rest = nexus::app::window_prax::reply_greedy_lines(text.substr(at), width, bytes);
    lines.insert(lines.end(), rest.begin(), rest.end());
    return lines;
}

void printLines(const char* when, const char* name, const std::vector<std::string_view>& lines) {
    std::printf("%s %s\n", when, name);
    if (lines.empty()) std::printf("  (empty)\n");
    for (const auto line : lines) std::printf("  |%.*s|\n", int(line.size()), line.data());
}

bool oneShortWord(std::string_view line, float width) {
    if (line.empty() || line.find(' ') != std::string_view::npos || line.find('\t') != std::string_view::npos)
        return false;
    return bytes(line) <= width * 0.5f;
}

void show(const char* name, std::string_view text, float width) {
    const auto before = nexus::app::window_prax::reply_greedy_lines(text, width, bytes);
    const auto at = nexus::app::window_prax::reply_orphan_break(text, width, bytes);
    const auto after = linesAfter(text, width, at);
    printLines("BEFORE", name, before);
    std::printf("  break %s\n", at == std::string_view::npos ? "none" : std::to_string(at).c_str());
    printLines("AFTER", name, after);
}

void orphanPullsAWord() {
    constexpr std::string_view text = "aaaa bbbb cccc dddd ee";
    constexpr float width = 20;
    show("orphan", text, width);
    const auto before = nexus::app::window_prax::reply_greedy_lines(text, width, bytes);
    const auto at = nexus::app::window_prax::reply_orphan_break(text, width, bytes);
    const auto after = linesAfter(text, width, at);
    CHECK(!before.empty() && oneShortWord(before.back(), width));
    CHECK(!after.empty() && !oneShortWord(after.back(), width));
    CHECK(after.back() == "dddd ee");
}

void normalLastLineStays() {
    constexpr std::string_view text = "aaaa bbbb cccc dddd ee ff";
    constexpr float width = 20;
    show("normal", text, width);
    const auto before = nexus::app::window_prax::reply_greedy_lines(text, width, bytes);
    const auto at = nexus::app::window_prax::reply_orphan_break(text, width, bytes);
    const auto after = linesAfter(text, width, at);
    CHECK(!before.empty() && !oneShortWord(before.back(), width));
    CHECK(at == std::string_view::npos);
    CHECK(after == before);
}

void pullThatCannotFitStays() {
    constexpr std::string_view text = "zz bbbbbb zzzz";
    constexpr float width = 10;
    show("no-room", text, width);
    const auto before = nexus::app::window_prax::reply_greedy_lines(text, width, bytes);
    const auto after = linesAfter(text, width, nexus::app::window_prax::reply_orphan_break(text, width, bytes));
    CHECK(after == before);
}

void longLastWordStays() {
    constexpr std::string_view text = "aa bbbbbbbb";
    constexpr float width = 10;
    show("not-short", text, width);
    const auto before = nexus::app::window_prax::reply_greedy_lines(text, width, bytes);
    const auto after = linesAfter(text, width, nexus::app::window_prax::reply_orphan_break(text, width, bytes));
    CHECK(!before.empty() && before.back() == "bbbbbbbb");
    CHECK(after == before);
}

void singleWordLineStays() {
    constexpr std::string_view text = "abcdefghi zz";
    constexpr float width = 10;
    show("one-word-line", text, width);
    CHECK(linesAfter(text, width, nexus::app::window_prax::reply_orphan_break(text, width, bytes)) ==
        nexus::app::window_prax::reply_greedy_lines(text, width, bytes));
}


// A word wider than the line (a long path, inline code) is split inside the word by the layout, not put on a line of
// its own as the greedy count would: the paragraph keeps the layout's breaks, though the count finds an orphan after it.
void overlongWordKeepsTheLayoutsBreaks() {
    const std::string text = std::string(30, 'x') + " eeee ffff gggg hhhh i";
    constexpr float width = 20;
    show("overlong", text, width);
    CHECK(nexus::app::window_prax::reply_orphan_break(text, width, bytes) == std::string_view::npos);

}
} // namespace

int main() {
    orphanPullsAWord();
    normalLastLineStays();
    pullThatCannotFitStays();
    longLastWordStays();
    singleWordLineStays();
    overlongWordKeepsTheLayoutsBreaks();
    if (failures) {
        std::fprintf(stderr, "%d reply orphan checks failed\n", failures);
        return 1;
    }
    std::printf("reply orphan tests passed\n");
    return 0;
}
