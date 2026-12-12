// The reading features' pure logic: a quoted AI selection's text and its insertion into a draft (chat_selection.h
// quoteForPrompt, Model::insert_text), a bus message's sender and body (bus_line.h), and the find bar's matches and
// cursor (transcript_find.h). No OS, no clock, no window, no network.

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "bus_line.h"
#include "chat_markdown.h"
#include "chat_selection.h"
#include "model.h"
#include "transcript_find.h"
#include "window_app.h"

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
    TranscriptFind options;
    t[1].text = "Apple";
    options.setQuery("apple");
    options.refresh(t, 1, units);
    CHECK(options.count() == 4);
    options.configure({true, true, false});
    options.refresh(t, 1, units);
    CHECK(options.count() == 3 && options.position() == 0u);
    options.previous();
    CHECK(options.position() == 0u);
    options.next();
    options.next();
    options.next();
    CHECK(options.position() == 2u);
    options.configure({});
    options.refresh(t, 1, units);
    CHECK(options.count() == 4 && options.position() == 3u);
    t[1].text = "no";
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
    TranscriptFind oldest;
    oldest.configure({false, true, true});
    oldest.setQuery("apple");
    oldest.refresh(t, 1, units, false, 3);
    CHECK(oldest.pending() && oldest.count() == 1 && oldest.current()->entry == 0);
}

} // namespace

// A heading belongs to what is under it (chat_markdown.h chatGapAbove; Glenn, 2026-12-03: "they don't feel
// \"connected\""): the block after a `#` line or a line bold throughout stands at the heading's gap, a paragraph leads into
// the list right after it, and everything else keeps a paragraph's blank line.
void blockGaps() {
    const auto gaps = [](std::string_view source, bool breaks) {
        const auto p = parseChatMarkdown(source, breaks);
        std::vector<ChatGap> out;
        for (size_t i = 0; i < p.size(); ++i) out.push_back(chatGapAbove(p, i));
        return out;
    };
    using enum ChatGap;
    CHECK(gaps("Intro.\n\n## Findings\n\nText.", false) == std::vector<ChatGap>({Paragraph, Paragraph, AfterHeading}));
    CHECK(gaps("# Title\n\n- one\n- two", false) == std::vector<ChatGap>({Paragraph, AfterHeading, Paragraph}));
    CHECK(gaps("**Session info**\n\n- **AI:** ada", true) == std::vector<ChatGap>({Paragraph, AfterHeading}));
    CHECK(gaps("Lead:\n\n- one\n- two\n\nAfter.", false) == std::vector<ChatGap>({Paragraph, LeadIn, Paragraph, Paragraph}));
    // Glenn's live reply (nexus 1.0.6): a bold label over its list heads it; the paragraph after the list keeps its line.
    CHECK(gaps("**Likely outcomes:**\n\n* item one\n* item two\n\nNothing changes.", false) ==
        std::vector<ChatGap>({Paragraph, AfterHeading, Paragraph, Paragraph}));
    // A bold lead-in with words after it is a paragraph, not a heading; a bold list item heads nothing.
    CHECK(gaps("**Note:** words.\n\nNext.", false) == std::vector<ChatGap>({Paragraph, Paragraph}));
    CHECK(gaps("- **bold item**\n- next", false) == std::vector<ChatGap>({Paragraph, Paragraph}));
    // A quote keeps its own gap (view.cpp quoteMargins); a heading over a table or code still heads it.
    CHECK(gaps("## H\n\n> quoted", false) == std::vector<ChatGap>({Paragraph, Paragraph}));
    CHECK(gaps("## H\n\n| a |\n|---|\n| 1 |", false) == std::vector<ChatGap>({Paragraph, AfterHeading}));
    CHECK(gaps("## H\n\n```\ncode\n```", false) == std::vector<ChatGap>({Paragraph, AfterHeading}));
    CHECK(!chatHeading(parseChatMarkdown("```\n**x**\n```", false).front()));
}

// What you typed is what you see (Glenn, 2026-12-05: a stray `=` on the line under his message drew it as a title,
// "massively larger" than the prompt had shown it): a person's bubble draws a heading's text as the prompt drew it, at
// the body's size and weight, with the underline or `#` out of sight as before; an AI's reply keeps its headings, and
// transcript_style.person_headings "headings" gives a person's back.
void personHeadingsAsPrompt() {
    const auto ai = parseChatMarkdown("x\n=", false);
    CHECK(ai.size() == 1 && ai[0].runs.size() == 1 && ai[0].runs[0].text == "x" &&
          ai[0].runs[0].role == PrKitTextRole_Title);
    for (const char* source : {"x\n=", "x\n-", "x\n===", "x\n---", "# x", "## x", "### x"}) {
        const auto person = chatAsPrompt(parseChatMarkdown(source, true));
        CHECK(person && person->size() == 1 && person->front().runs.size() == 1);
        if (!person || person->empty() || person->front().runs.empty()) continue;
        CHECK(person->front().runs[0].text == "x" && person->front().runs[0].role == PrKitTextRole_Body);
        CHECK(!chatHeading(person->front()));
    }
    // As the prompt draws a heading's text (the same parse: inside a heading its bold reads as the heading, so the
    // prompt draws it plain): plain, and its code still code. Text that holds no heading is left as it is.
    const auto mixed = chatAsPrompt(parseChatMarkdown("# a **b** `c`", true));
    CHECK(mixed && mixed->front().runs.size() == 2 && mixed->front().runs[0].role == PrKitTextRole_Body &&
          mixed->front().runs[0].text.starts_with("a b") && mixed->front().runs[1].role == PrKitTextRole_Mono &&
          mixed->front().runs[1].text == "c");
    CHECK(!chatAsPrompt(parseChatMarkdown("plain, **bold** and *italic*\nsecond line", true)));

    // The person's bubble (bubbleParagraphs, which View::message draws): as the prompt by default; an AI's, a notice's
    // and a bus message's as they parse; "headings" draws a person's as an AI's.
    const auto stored = parseChatMarkdown("I'd like a new class of problem. Solve this problem, but do it in fixed point.\n=", true);
    TranscriptStyle style;
    CHECK(style.personHeadingsAsPrompt);
    const auto drawn = bubbleParagraphs(style, EntryKind::Person, stored);
    CHECK(drawn && drawn->front().runs.front().role == PrKitTextRole_Body);
    CHECK(!bubbleParagraphs(style, EntryKind::AI, stored) && !bubbleParagraphs(style, EntryKind::Notice, stored) &&
          !bubbleParagraphs(style, EntryKind::Bus, stored));
    std::string why;
    CHECK(readTranscriptStyleJson(R"({"person_headings":"headings"})", style, why) && !style.personHeadingsAsPrompt);
    CHECK(!bubbleParagraphs(style, EntryKind::Person, stored));
    CHECK(readTranscriptStyleJson(R"({"person_headings":"as_prompt"})", style, why) && style.personHeadingsAsPrompt);
    CHECK(readTranscriptStyleJson("{}", style, why) && style.personHeadingsAsPrompt);
    CHECK(!readTranscriptStyleJson(R"({"person_headings":"big"})", style, why) && why.find("person_headings") != std::string::npos);
}

// The /info answer read as rows (chat_markdown.h chatSessionInfo), each fact exactly as the server wrote it.
void sessionInfoRows() {
    const auto info = chatSessionInfo("**Session info**\n\n- **AI:** ada\n- **Harness:** claude\n"
        "- **Model:** `opus` → `claude-opus-5-5`\n\n**Working directories**\n\n- `/a/b`\n- `/c`");
    CHECK(info.size() == 2);
    if (info.size() == 2) {
        CHECK(info[0].title == "Session info" && info[1].title == "Working directories");
        CHECK(info[0].rows == std::vector<ChatInfoRow>({{"AI", "ada"}, {"Harness", "claude"},
            {"Model", "`opus` → `claude-opus-5-5`"}}));
        CHECK(info[1].rows == std::vector<ChatInfoRow>({{"", "`/a/b`"}, {"", "`/c`"}}));
    }
    const auto unreported = chatSessionInfo("**Session info**\n\n- **AI:** ada\n\n**Working directories**\n\nUnreported");
    CHECK(unreported.size() == 2 && unreported[1].rows == std::vector<ChatInfoRow>({{"", "Unreported"}}));
    CHECK(chatSessionInfo("**Usage**\n\nWeekly 50% left").empty());
    CHECK(chatSessionInfo("Session info").empty());
    CHECK(chatSessionInfo("**Session info**\n\n").empty());
}

// A table cell written whole between `==` is highlighted, its markers gone, and a copy writes them back; `==` inside a
// cell's words, a cell of `==` alone and code are text (/agents' total; ChatCell::highlight).
void tableCellHighlight() {
    const auto table = parseChatMarkdown("| Model | Agents |\n|:--|:-:|\n| a == b | ==**7**== |\n| ==== | `==x==` |\n"
        "| ==6== | 6 |", true);
    CHECK(table.size() == 1 && table.front().tableRows.size() == 4);
    if (table.size() != 1 || table.front().tableRows.size() != 4) return;
    const auto& rows = table.front().tableRows;
    CHECK(!rows[1][0].highlight && rows[1][0].runs.size() == 1 && rows[1][0].runs[0].text == "a == b");
    CHECK(rows[1][1].highlight && rows[1][1].runs.size() == 1 && rows[1][1].runs[0].text == "7" &&
          rows[1][1].runs[0].role == PrKitTextRole_Strong);
    CHECK(rows[1][1].align == PrKitTextAlign_Center);
    CHECK(!rows[2][0].highlight && !rows[2][1].highlight);
    CHECK(rows[3][0].highlight && rows[3][0].runs.size() == 1 && rows[3][0].runs[0].text == "6" && !rows[3][1].highlight);
    CHECK(chatTableMarkdown(table.front()).find("| a == b | ==**7**== |") != std::string::npos);
}

// A local image in a table's cell is its text and " (path)", as a web image is there: a cell holds runs only, and the
// image's own paragraph (a path image anywhere else) left the cell's end and the text after it on a paragraph with no
// table rows (an empty vector's back(): a crash under _GLIBCXX_ASSERTIONS). Outside a table it is still its own
// paragraph. Plant: drop `!inTable` from the Image case in chat_markdown.cpp.
void tableCellLocalImage() {
    const auto text = [](const ChatCell& cell) {
        std::string out;
        for (const auto& run : cell.runs) out += run.text;
        return out;
    };
    for (const char* source : {"| a | b |\n|---|---|\n| ![x](/tmp/x.png) | y |\n",
                               "| a | b |\n|---|---|\n| ![x](/tmp/x.png) after | y |\n"}) {
        const auto table = parseChatMarkdown(source, true);
        CHECK(table.size() == 1);
        if (table.size() != 1) continue;
        CHECK(table.front().image.empty() && table.front().tableRows.size() == 2);
        if (table.front().tableRows.size() != 2 || table.front().tableRows[1].size() != 2) continue;
        const auto& row = table.front().tableRows[1];
        CHECK(text(row[0]).starts_with("x (/tmp/x.png)") && text(row[1]) == "y");
    }
    const auto alone = parseChatMarkdown("before\n\n![x](/tmp/x.png)\n\nafter", true);
    CHECK(std::count_if(alone.begin(), alone.end(), [](const ChatParagraph& p) {
        return p.image == "/tmp/x.png" && p.alt == "x"; }) == 1);
}

int main() {
    tableCellHighlight();
    tableCellLocalImage();
    quotes();
    busLines();
    finds();
    findKeepsUnits();
    findMakesUnitsOverFrames();
    blockGaps();
    personHeadingsAsPrompt();
    sessionInfoRows();
    if (failures) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("reading: quotes, bus lines and the find bar's matches\n");
    return 0;
}
