#include "../transcript_search.h"

#include <array>
#include <cstdio>
#include <cstdlib>

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "check failed at line %d\n", __LINE__); std::abort(); } } while (false)

using nexus::window::TranscriptSearch;
using nexus::window::TranscriptSearchEntry;
using nexus::window::TranscriptSearchHit;
using namespace std::literals;

int main() {
    TranscriptSearch search;
    const std::array older{"aA aaa"sv, "a"sv, "a"sv};
    const std::array newer{"AA"sv};
    const std::array extended{
        TranscriptSearchEntry{1, newer}, TranscriptSearchEntry{2, older},
        TranscriptSearchEntry{3, newer}, TranscriptSearchEntry{4, newer}};
    const auto entries = std::span(extended).subspan(1, 2);
    search.set_query("AA");
    search.refresh(entries, 1, 2);
    CHECK(search.pending());
    CHECK(search.hits().size() == 1);
    CHECK((search.current() == TranscriptSearchHit{3, 0, 0}));
    search.refresh(entries, 1, 2);
    CHECK(!search.pending());
    CHECK(search.hits().size() == 3);
    search.previous();
    CHECK((search.current() == TranscriptSearchHit{2, 0, 3}));

    for (int frame = 0; frame < 4; ++frame) search.refresh(extended, 2, 2);
    CHECK((search.current() == TranscriptSearchHit{2, 0, 3}));
    search.next();
    search.next();
    CHECK((search.current() == TranscriptSearchHit{4, 0, 0}));
    search.next();
    CHECK((search.current() == TranscriptSearchHit{1, 0, 0}));

    search.set_query("a");
    search.refresh(extended, 2);
    CHECK((search.current() == TranscriptSearchHit{4, 0, 1}));
    search.set_query("");
    search.refresh(extended, 2);
    CHECK(search.hits().empty());

    search.set_query(std::string(255, 'x') + "\xc3\xa9");
    CHECK(search.query().size() == 255);

    const std::string large(TranscriptSearch::hit_limit + 3, 'a');
    const std::array large_unit{std::string_view{large}};
    const std::array large_entries{extended[1], TranscriptSearchEntry{5, large_unit}};
    search.set_query("a");
    search.refresh(large_entries, 3);
    CHECK(search.capped());
    CHECK(!search.pending());
    CHECK(search.hits().size() == TranscriptSearch::hit_limit);
    CHECK(search.hits().front().offset == large.size() - 1);
    CHECK(search.hits().back().offset == 3);
    search.refresh(large_entries, 3);
    CHECK(search.hits().back().offset == 3);
}
