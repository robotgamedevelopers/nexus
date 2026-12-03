// The reading features' pure logic: a quoted AI selection's text and its insertion into a draft (chat_selection.h
// quoteForPrompt, Model::insert_text), a bus message's sender and body (bus_line.h), and the find bar's matches and
// cursor (transcript_find.h). No OS, no clock, no window, no network.

#include <cstdio>
#include <string>
#include <vector>

#include "bus_line.h"
#include "chat_selection.h"
#include "model.h"
#include "transcript_find.h"

namespace {

using namespace nexus;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

void quotes() {
    CHECK(quoteForPrompt("One line.", "") == "> One line.\n\n");
    CHECK(quoteForPrompt("First.\n\nSecond.\n", "") == "> First.\n>\n> Second.\n\n");
    CHECK(quoteForPrompt("Line\r\nNext", "") == "> Line\n> Next\n\n");
    CHECK(quoteForPrompt("Q", "Hi") == "\n\n> Q\n\n");
    CHECK(quoteForPrompt("Q", "Hi\n") == "\n> Q\n\n");
    CHECK(quoteForPrompt("Q", "Hi\n\n") == "> Q\n\n");
    CHECK(quoteForPrompt("\n \n", "Hi").empty());

    Model m({{"ada", "m"}});
    m.set_draft(0, "ab\xc3\xa9z");
    std::size_t after = 0;
    CHECK(m.insert_text(0, 3, "X", &after));        // inside é: goes before it
    CHECK(m.tab(0).draft == "abX\xc3\xa9z" && after == 3);
    CHECK(m.insert_text(0, 99, "!", &after) && m.tab(0).draft.back() == '!' && after == m.tab(0).draft.size());
}

// A bus message's sender line and body, which the window shows whole under "message from <sender>".
void busLines() {
    const auto line = busLine("nexus/emma\n## **Build is green**\n\nDetails follow.");
    CHECK(line.sender == "nexus/emma" && line.body == "## **Build is green**\n\nDetails follow.");
    CHECK(busLine("no sender line").sender.empty() && busLine("no sender line").body == "no sender line");
}

void finds() {
    CHECK((TranscriptFind::find("Apple apple APPLE", "apple") == std::vector<std::size_t>{0, 6, 12}));
    CHECK((TranscriptFind::find("aaaa", "aa") == std::vector<std::size_t>{0, 2}));
    CHECK(TranscriptFind::find("é", "É").empty());   // only ASCII letters fold
    std::vector<Entry> t{{EntryKind::AI, "one apple", 0, 5}, {EntryKind::AI, "no", 0, 6}, {EntryKind::AI, "apple apple", 0, 7}};
    const auto units = [&](std::size_t i) { return std::vector<std::string>{t[i].text}; };
    TranscriptFind f;
    f.setQuery("apple");
    f.refresh(t, 1, units);
    CHECK(f.count() == 3 && f.position() == 2u && f.current()->origin == 7 && f.current()->ordinal == 1);
    CHECK(f.matchesIn(0) == 1 && f.matchesIn(1) == 0 && f.matchesIn(2) == 2);
    f.next();
    CHECK(f.position() == 0u);
    f.previous();
    f.previous();
    CHECK(f.position() == 1u && f.current()->origin == 7 && f.current()->ordinal == 0);
    // History arrives before: the cursor stays on its match.
    t.insert(t.begin(), Entry{EntryKind::AI, "apple history", 0, 4});
    f.refresh(t, 2, units);
    CHECK(f.count() == 4 && f.position() == 2u && f.current()->origin == 7 && f.current()->ordinal == 0);
    // Its entry goes: the next match after it.
    t.pop_back();
    f.refresh(t, 3, units);
    CHECK(f.count() == 2 && f.position() == 1u && f.current()->origin == 5);
    f.setQuery("");
    f.refresh(t, 3, units);
    CHECK(f.count() == 0 && !f.current());
    f.setQuery(std::string(300, 'q'));
    CHECK(f.query().size() == TranscriptFind::kMaxQueryBytes);
}

// An entry from the server keeps its units: a new query searches them without asking again, an entry that grows or
// changes kind is asked again, and forget() lets go of them all (docs/frame-budget.md, the audit of 2026-12-02).
void findKeepsUnits() {
    std::vector<Entry> t{
        {EntryKind::AI, "Apple pie", 0, 1}, {EntryKind::AI, "an APPLE", 0, 2}, {EntryKind::Person, "apple", 0, 0}};
    std::vector<int> asked(3, 0);
    const auto units = [&](std::size_t i) {
        ++asked[i];
        return std::vector<std::string>{t[i].text, "and an apple"};
    };
    TranscriptFind f;
    f.setQuery("apple");
    f.refresh(t, 1, units);
    CHECK(f.count() == 6 && asked == (std::vector<int>{1, 1, 1}));
    // A new query: the kept units, case folded as find() folds; the window's own entry (no origin) is asked again.
    f.setQuery("APPLE P");
    f.refresh(t, 1, units);
    CHECK(f.count() == 1 && f.matchesIn(0) == 1 && asked == (std::vector<int>{1, 1, 2}));
    f.setQuery("an");
    f.refresh(t, 1, units);
    CHECK(f.count() == 7 && f.matchesIn(1) == 3 && asked == (std::vector<int>{1, 1, 3}));
    // The open entry grows: only it is asked again, and its count is the new text's.
    t[1].text = "an APPLE and more";
    f.refresh(t, 2, units);
    CHECK(f.count() == 8 && f.matchesIn(1) == 4 && asked == (std::vector<int>{1, 2, 4}));
    // It changes kind at the same length: asked again.
    t[0].kind = EntryKind::Notice;
    f.refresh(t, 3, units);
    CHECK(asked == (std::vector<int>{2, 2, 5}));
    // Forgotten: every entry is asked again.
    f.forget();
    f.refresh(t, 3, units, true);
    CHECK(f.count() == 8 && asked == (std::vector<int>{3, 3, 6}));
}

// The find bar makes units within a budget of bytes a call, the newest entries first, and counts only what is made:
// pending() until every entry is made, and the cursor stays on its match as older matches are counted.
void findMakesUnitsOverFrames() {
    std::vector<Entry> t;
    for (std::uint64_t i = 0; i < 10; ++i) t.push_back({EntryKind::AI, "apple " + std::to_string(i), 0, i + 1});
    std::vector<int> asked(t.size(), 0);
    const auto units = [&](std::size_t i) {
        ++asked[i];
        return std::vector<std::string>{t[i].text};
    };
    TranscriptFind f;
    // The bar opens with no query: it starts making units, two entries (7 bytes each) a call.
    f.refresh(t, 1, units, true, 14);
    CHECK(f.pending() && f.count() == 0 && asked[9] == 1 && asked[8] == 1 && asked[7] == 0);
    f.setQuery("apple");
    f.refresh(t, 1, units, true, 14);
    CHECK(f.pending() && f.count() == 4 && f.current() && f.current()->entry == 9);
    f.previous();       // on entry 8
    // An entry past the whole budget is made alone; a budget of 0 makes nothing and counts what is made.
    f.refresh(t, 1, units, false, 3);
    CHECK(f.pending() && f.count() == 5 && f.current()->entry == 8);
    f.refresh(t, 1, units, false, 0);
    CHECK(f.pending() && f.count() == 5);
    for (int i = 0; i < 10 && f.pending(); ++i) f.refresh(t, 1, units, false, 14);
    CHECK(!f.pending() && f.count() == 10 && f.current()->entry == 8);
    CHECK(asked == std::vector<int>(t.size(), 1));     // each made once
    // With no budget, as before: every entry at once.
    TranscriptFind g;
    g.setQuery("apple");
    g.refresh(t, 1, units);
    CHECK(!g.pending() && g.count() == 10 && g.current()->entry == 9);
}

} // namespace

int main() {
    quotes();
    busLines();
    finds();
    findKeepsUnits();
    findMakesUnitsOverFrames();
    if (failures) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("reading: quotes, bus lines and the find bar's matches\n");
    return 0;
}
