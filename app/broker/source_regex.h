// nexus application, layer A7: the regular expressions nexus_source's grep matches with (docs/house.md).
//
// v1 served nexus_source from each driver, matching with Python's `re` (drivers/rpc/nexus_rpc/house_tool.py) and
// JavaScript's RegExp under a vm timeout (drivers/claude/src/house.ts). Both backtrack, so a pattern like (a+)+$ could
// hold a driver for as long as the timeout let it. The broker answers every AI from one process, so here the bad case
// is made impossible rather than timed: a pattern compiles to a Thompson NFA and a line is searched by simulating it
// (a Pike VM without captures), in time linear in the line times the program, with no recursion at match time.
//
// The syntax is Python's, minus what is not regular: literals and escapes (\t \n \r \f \v \a \0 \xhh \uhhhh
// \Uhhhhhhhh), ., ^, $, \A, \Z, \b, \B, classes [..] with ranges and \d \w \s \D \W \S, groups ( ), (?: ),
// (?P<name> ), comments (?# ), alternation |, and the quantifiers * + ? {m} {m,} {,n} {m,n}, each greedy, lazy or
// possessive (one meaning when the question is only "does this line match"). Global flags at the start: (?i) folds
// ASCII and Latin-1 case; a, u, s and m change nothing on a single line. Backreferences, lookaround, conditionals,
// scoped flags and verbose mode are refused, each with its reason.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::broker::source_regex {

// The largest program a pattern may compile to, in instructions; and the largest count in {m,n}.
inline constexpr std::size_t kMaxProgram = 20000;
inline constexpr int kMaxRepeat = 1000;
inline constexpr int kMaxNesting = 200;

class Regex {
public:
    // Compiles `pattern` (UTF-8). False, with `why` in the manner of Python's re.error ("... at position N").
    bool compile(std::string_view pattern, std::string& why);
    // Whether `line` (code points) holds a match anywhere, as Python's re.search on one line.
    bool search(const std::u32string& line) const;

    struct ClassSet {
        std::vector<std::pair<char32_t, char32_t>> ranges;
        // Built-in classes inside the set: d, w, s and their negations D, W, S.
        std::string builtins;
        bool negate = false;
    };
    enum class Op : unsigned char { Char, Any, Class, Split, Jmp, Bol, Eol, WordB, NotWordB, Match };
    struct Inst {
        Op op = Op::Match;
        char32_t c = 0;
        int x = 0, y = 0;  // Split: both targets; Jmp: x; Class: x is the class index
    };

private:
    bool matches(const Inst& inst, char32_t c) const;
    bool in_class(const ClassSet& set, char32_t c) const;
    // Adds `pc` and every instruction reached from it without consuming to `list`; true when one is Match.
    bool add_thread(std::vector<int>& list, unsigned gen, int pc, const std::u32string& line, std::size_t pos) const;

    std::vector<Inst> prog_;
    std::vector<ClassSet> classes_;
    bool icase_ = false;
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
