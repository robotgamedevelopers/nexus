// nexus application, layer A7: the regular expressions nexus_source's grep matches with (docs/house.md).
//
// v1 served nexus_source from each driver, matching with Python's `re` (drivers/rpc/nexus_rpc/house_tool.py) and
// JavaScript's RegExp under a vm timeout (drivers/claude/src/house.ts). Both backtrack, so a pattern like (a+)+$ could
// hold a driver for as long as the timeout let it. The broker answers every AI from one process, so here the bad case
// is made impossible rather than timed: a pattern compiles to a Thompson NFA and a line is searched by simulating it
// (a Pike VM without captures), in time linear in the line times the program, with no recursion at match time.
//
// What a pattern means is Python's (3.14, Unicode 16): the parser is a port of CPython's re/_parser.py, so a pattern
// Python refuses is refused with Python's words and position, and the matching follows re/_compiler.py and _sre for
// flags (i, m, s, x, a, u; global at the start or scoped), Unicode \w \d \s \b, case folding with CPython's extra
// cases, and \N{...} names and aliases. The Unicode tables (source_regex_unicode.inc) are generated from Python by
// tools/source-regex/unicode_tables.py. What a linear-time matcher cannot do is refused once the pattern has parsed
// as Python would parse it: backreferences, lookaround, conditional groups, atomic groups and possessive repeats, and
// a repeat count over kMaxRepeat; so is a pattern whose program would exceed kMaxProgram.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::broker::source_regex {

// The largest program a pattern may compile to, in instructions; the largest count in {m,n}; the deepest nesting.
inline constexpr std::size_t kMaxProgram = 20000;
inline constexpr int kMaxRepeat = 1000;
inline constexpr int kMaxNesting = 200;

class Regex {
public:
    // Compiles `pattern` (UTF-8). False, with `why` as Python's re.error says it ("... at position N").
    bool compile(std::string_view pattern, std::string& why);
    // Whether `line` (code points) holds a match anywhere, as Python's re.search on that line.
    bool search(const std::u32string& line) const;

    // A compiled character set (re/_compiler.py's _optimize_charset): members after folding, the ranges kept whole
    // (non-BMP ranges under IGNORECASE), and the categories, tested on the folded character.
    struct ClassSet {
        std::vector<std::pair<char32_t, char32_t>> ranges;
        std::vector<std::pair<char32_t, char32_t>> whole;  // tested on fold(c), and on upper(fold(c)) when unicode
        std::string categories;                            // d D w W s S
        bool negate = false;
        bool ascii = false;      // categories are ASCII-only ((?a))
        unsigned char fold = 0;  // 0: none, 1: ASCII lowercase, 2: Unicode lowercase
    };
    enum class Op : unsigned char { Char, Any, AnyAll, Class, Split, Jmp, At, Match };
    struct Inst {
        Op op = Op::Match;
        char32_t c = 0;
        int x = 0, y = 0;  // Split: both targets; Jmp: x; Class: x is the class index; At: x the kind, y the flags
    };

private:
    bool matches(const Inst& inst, char32_t c) const;
    bool in_class(const ClassSet& set, char32_t c) const;
    // Adds `pc` and every instruction reached from it without consuming to `list`; true when one is Match.
    bool add_thread(std::vector<int>& list, unsigned gen, int pc, const std::u32string& line, std::size_t pos) const;

    std::vector<Inst> prog_;
    std::vector<ClassSet> classes_;
    // Scratch for search, kept between lines: a Regex is used by one call at a time.
    mutable std::vector<unsigned> mark_;
    mutable std::vector<int> stack_;
    mutable unsigned gen_ = 0;
    friend class Compiler;
};

// UTF-8 to code points, each invalid sequence's maximal subpart becoming U+FFFD (as Python's errors="replace").
std::u32string decode_utf8(std::string_view bytes);
// Code points to UTF-8.
std::string encode_utf8(const std::u32string& text);

}  // namespace nexus::app::broker::source_regex
