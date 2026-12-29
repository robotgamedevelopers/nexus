// nexus_source grep's regular expression, matched one line at a time in time linear in the line (a Thompson NFA with a
// visited set): no pattern backtracks, so none has to be stopped by a clock. It takes what a code search uses:
// literals, ., [classes], \d \w \s \b (and their capitals), \A \Z ^ $, ( ) (?: ), |, * + ? {m,n} and their lazy forms
// (which match the same lines), \xHH and \uHHHH, and (?i) at the start (letters A to Z only). Look-around,
// back-references and other flags are refused by name.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::broker {

// The code points of UTF-8 text; a byte that is no part of one is U+FFFD.
std::vector<char32_t> utf8_code_points(std::string_view text);
// The first `count` of them as UTF-8 again.
std::string utf8_text(const std::vector<char32_t>& code_points, std::size_t count);

class LineRegex {
public:
    // False, with why, for a pattern that is not one this takes.
    bool compile(std::string_view pattern, std::string& why);

    enum class Hit { No, Yes, Budget, Stopped };
    // Whether the line holds a match. Each state visited adds to `steps`, and a class what looking a character up in it
    // costs; past `budget` the answer is Budget. `stop` is read every few thousand steps.
    Hit search(std::string_view line, std::uint64_t& steps, std::uint64_t budget, const std::atomic<bool>& stop) const;

    // Text every matching line holds (empty: none known). A file or line without it need not be searched.
    const std::string& required() const { return required_; }

    struct State {
        enum Op : unsigned char { Split, Char, Any, Class, Begin, End, Bound, Match } op = Match;
        bool negated = false;  // Class: outside its ranges; Bound: \B
        char32_t c = 0;
        int next = -1, other = -1;
        std::uint32_t set = 0;  // Class: which of classes_; a repeat copies the state, never the ranges
    };
    using Ranges = std::vector<std::pair<char32_t, char32_t>>;  // in order, none touching the next
    // What the compiled pattern holds in memory, about.
    std::size_t bytes() const;

private:
    std::vector<State> states_;
    std::vector<Ranges> classes_;
    bool fold_ = false;  // (?i)
    int start_ = -1;
    std::string required_;
};

}  // namespace nexus::app::broker
