// The reading features' pure logic: a quoted AI selection's text and its insertion into a draft (chat_selection.h
// quoteForPrompt, Model::insert_text), a bus message's collapsed line (bus_line.h), and the find bar's matches and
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

void busLines() {
    const auto line = busLine("nexus/emma\n## **Build is green**\n\nDetails follow.");
    CHECK(line.sender == "nexus/emma" && line.subject == "Build is green");
    CHECK(line.size == byteSize(line.body.size()));
    CHECK(byteSize(820) == "820 B" && byteSize(2458) == "2.4 KB" && byteSize(1363149) == "1.3 MB");
    CHECK(busLine("peer\n\n\n  first words").subject == "first words");
    const auto long_ = busLine("peer\n" + std::string(200, 'a'));
    CHECK(long_.subject.size() == kSubjectBytes + std::string("…").size());
    CHECK(busLine("no sender line").sender.empty());
}

// The collapsed bubble's summary (Glenn, 2026-11-29: "message from nexus/stella", and "If a nice human readable
// summary can be written, then great!"): hashes and PR numbers dropped, a dangling connector dropped, and none when
// the line is long, code-like or mostly jargon.
void busSummaries() {
    CHECK(busSummary("Final re-review 17e83f7: original cases cleared; two spill fixes for #166") ==
          "Final re-review: original cases cleared; two spill fixes");
    CHECK(busSummary("Review passed, two small fixes") == "Review passed, two small fixes");
    CHECK(busSummary("17e83f7 #166").empty());
    CHECK(busSummary("see src/server/drivers.cpp line 12").empty());
    CHECK(busSummary("ok").empty());
    CHECK(busSummary(std::string(100, 'a') + " b").empty());
    CHECK(busSummary("").empty());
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

} // namespace

int main() {
    quotes();
    busLines();
    busSummaries();
    finds();
    if (failures) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("reading: quotes, bus lines and the find bar's matches\n");
    return 0;
}
