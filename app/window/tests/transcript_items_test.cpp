// The transcript's items (app/window/transcript_items.h) and what an entry says of itself (app/window/entry_lines.h):
// v1.0.80's own cases, over the grouping alone (tests/window/test_input.cpp switchRunIsOneBubble,
// compactionIsOneBubble, peerTalkHiddenShowsNothing, peerShownDecides, hideModeKeepsThePlace, toolLines and the
// long entries'), and that a round's work does not grow with the conversation.
//
// Unit test: no clock, no file, no network.
#include "../transcript_items.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace nexus::app::window;

int failures = 0;
void check(bool passed, const char* what, int line) {
    if (passed) return;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
    ++failures;
}
#define CHECK(x) check((x), #x, __LINE__)

Entry entry(EntryKind kind, std::string text) {
    static std::uint64_t seq = 0;
    Entry e;
    e.entry_seq = ++seq;
    e.kind = kind;
    e.text = std::move(text);
    return e;
}
Entry person(std::string text) { return entry(EntryKind::Person, std::move(text)); }
Entry ai(std::string text, bool continues = false) {
    Entry e = entry(EntryKind::Ai, std::move(text));
    e.continues = continues;
    return e;
}
Entry notice(std::string text) { return entry(EntryKind::CommandNotice, std::move(text)); }
Entry tool(std::string text) { return entry(EntryKind::Tool, std::move(text)); }
Entry bus(std::string text) { return entry(EntryKind::Bus, std::move(text)); }
Entry peer(Entry e) {
    e.peer = true;
    return e;
}
Entry switched(const std::string& email) {
    Entry e = notice("Switched to " + email + " (work)");
    e.account_email_end = static_cast<std::uint32_t>(12 + email.size());
    return e;
}
Entry compacted() {
    Entry e = notice("Compacted");
    e.compaction = true;
    return e;
}

EntryRules shipped() {
    EntryRules r;
    r.hidden_tool_prefixes = {"Agent:", "nexus_bus_send:"};
    r.hidden_notice_fragments = {"Signed in to ", "Switched to "};
    r.hides_tools = r.hides_bus = true;
    return r;
}
ItemSizes sizes() {
    ItemSizes s;
    s.entry_gap = 44.8f;
    s.line_pitch = 39.76f;
    s.list_item_gap = 9.94f;
    s.body_size = 28;
    s.bubble_padding_x = 29.96f;
    s.bubble_padding_y = 21;
    s.person_percent = 50;
    s.bubble_percent = 66.67f;
    s.tool_pitch = 28.4f;
    s.tool_gap = 8.4f;
    s.tool_padding_y = 8.4f;
    s.work_lines = 3;
    return s;
}

// A conversation and its items in both modes.
struct Table {
    std::vector<Entry> entries;
    EntryRules rules = shipped();
    ItemSizes size = sizes();
    TranscriptItems all, hidden;
    bool busy = false, growing_peer = false;

    ItemSource source(bool hide) const {
        return {entries, entries.size(), rules, size, hide, busy, growing_peer, true};
    }
    TranscriptItems& of(bool hide) { return hide ? hidden : all; }
    TranscriptItems& group(bool hide) {
        of(hide).group(source(hide), &of(!hide));
        return of(hide);
    }
    // Which entries each item starts at, "0 2 3".
    std::string starts(bool hide) {
        std::string out;
        for (const auto& item : group(hide).all()) out += (out.empty() ? "" : " ") + std::to_string(item.first);
        return out;
    }
};

void runs_are_one_bubble() {
    for (const bool hide : {true, false}) {
        Table t;
        t.entries = {person("hello"), switched("a@example.test")};
        CHECK(t.starts(hide) == "0 1");
        t.entries.push_back(switched("b@example.test"));
        CHECK(t.starts(hide) == "0 2");
        t.entries.push_back(switched("a@example.test"));
        t.entries.push_back(switched("c@example.test"));
        CHECK(t.starts(hide) == "0 4");
        // The person types and the AI works: that switch is history, and the next is a bubble of its own.
        t.entries.push_back(person("do it"));
        t.entries.push_back(ai("done"));
        t.entries.push_back(switched("d@example.test"));
        CHECK(t.starts(hide) == "0 4 5 6 7");
        t.entries.push_back(compacted());
        t.entries.push_back(compacted());
        CHECK(t.starts(hide) == "0 4 5 6 7 9");
    }
}

void tool_lines_are_one_group() {
    Table t;
    t.entries = {person("go"), tool("Bash: ls"), tool("Agent: look"), tool("Read: /a/b.cpp"), ai("done"), tool("Edit: /a/c")};
    CHECK(t.starts(false) == "0 1 3 4 5");   // the hidden line between ends the group, as it does in v1.0.80
    CHECK(t.starts(true) == "0 4");
    t.entries = {tool("Bash: ls"), tool("Bash: pwd")};
    t.all.clear();
    CHECK(t.group(false).size() == 1 && t.all[0].count == 2);
    // A group that grows is measured again.
    t.all.laid_out(900, {{0, 60.0f}}, t.size);
    CHECK(std::abs(t.all.height(0, t.source(false)) - 104.8f) < 0.01f);
    t.entries.push_back(tool("Bash: make"));
    t.group(false);
    CHECK(t.all[0].count == 3 && t.all[0].height == 0);
}

// AI text that goes on the block before it is one item with it, whatever is hidden between.
void a_cut_reply_is_one_text() {
    Table t;
    t.entries = {ai("see [name"), bus("emma\nhello"), ai("](https://example.com/)", true)};
    CHECK(t.starts(true) == "0" && t.hidden[0].count == 3);
    CHECK(t.starts(false) == "0 1 2" && t.all[2].gap == ItemGap::Entry);
    // Two replies with nothing shown between read as one, a paragraph's gap apart, in both modes.
    t.entries = {ai("one"), tool("Agent: x"), ai("two")};
    t.all.clear();
    t.hidden.clear();
    CHECK(t.starts(true) == "0 2" && t.hidden[1].gap == ItemGap::Reply);
    CHECK(t.starts(false) == "0 2" && t.all[1].gap == ItemGap::Reply);
}

void folded_peer_talk_shows_nothing() {
    Table t;
    t.rules.folds_peer_talk = true;
    t.entries = {person("hello"), ai("Hi there."), peer(bus("stella\nCan you check?")), peer(ai("Noted, checking.")),
                 peer(tool("nexus_bus_send: to stella")), peer(ai("Done with both.")), person("what are you two doing?")};
    CHECK(t.starts(true) == "0 1 6" && t.starts(false) == "0 1 2 3 5 6");
    // A question that ends a peer turn shows once the turn is over, and nothing after it is laid out until then.
    t = Table{};
    t.rules.folds_peer_talk = true;
    t.busy = true;
    t.entries = {peer(bus("stella\nShall we merge?")), peer(ai("Which branch, Stella?")),
                 peer(tool("nexus_bus_send: to stella")), peer(ai("Should I merge it **now?**"))};
    CHECK(t.starts(true).empty() && t.hidden.entries() == 3);
    t.busy = false;
    CHECK(t.starts(true) == "3" && t.hidden.entries() == 4);
    // Stock, the AI's own words show.
    t.rules.folds_peer_talk = false;
    t.hidden.clear();
    CHECK(t.starts(true) == "1 3");
}

void what_an_entry_shows() {
    const EntryRules rules = shipped();
    CHECK(!entry_hidden(switched("a@example.test"), rules, true));   // whatever the fragments say
    CHECK(entry_hidden(notice("Signed in to Claude"), rules, false));
    EntryRules quiet = rules;
    quiet.hides_notices = true;
    Entry answer = notice("The answer");
    CHECK(entry_hidden(answer, quiet, true) && !entry_hidden(answer, quiet, false));
    answer.answer = true;
    CHECK(!entry_hidden(answer, quiet, true) && !entry_hidden(compacted(), quiet, true));
    CHECK(entry_hidden(tool("Bash: ls"), rules, true) && !entry_hidden(tool("Bash: ls"), rules, false));

    CHECK(switch_line(switched("a@example.test")) == "Switched to a@example.test");
    Entry label = notice("Switched to spare");
    label.account_email_end = 12;
    CHECK(switch_line(label) == "Switched to spare" && switch_line(notice("Switched to spare")).empty());
    CHECK(bus_line("emma\nhi\nthere").sender == "emma" && bus_line("emma\nhi\nthere").body == "hi\nthere");
    CHECK(bus_line("no sender").sender.empty() && bus_line("no sender").body == "no sender");
    CHECK(merge_marker("Merging ada.112, ada.113.") == MergeMarker::Merging);
    CHECK(merge_marker("Closed all: ada.1.") == MergeMarker::ClosedAll);
    CHECK(merge_marker("Merging the two of them.") == MergeMarker::None && merge_marker("Compacted") == MergeMarker::None);
    CHECK(asks_question("Done.\n**Shall I?**") && asks_question("(ok?)\n") && !asks_question("What? No."));
}

void tool_labels() {
    const ToolWords previews{{"Read", "Read {filename}"}, {"Monitor", "Monitor {tail_file}"},
                             {"ToolSearch", "Find tool {selection}"}, {"TaskList", "List tasks"}};
    const ToolWords prompts{{"Bash", "$ "}, {"Read", ""}};
    const auto label = [&](const char* text) { return tool_label(text, previews, prompts); };
    CHECK(label("Read: /a/b/view.cpp") == "Read view.cpp");
    CHECK(label("Read: {\"path\": 1}") == "Read");   // no path to name: no trailing space
    CHECK(label("Bash: git status") == "$ git status");
    CHECK(label("Monitor: tail -n 40 -f '/var/log/my build.log' | grep x") == "Monitor my build.log");
    CHECK(label("Monitor: tail a.log b.log") == "Monitor");
    CHECK(label("ToolSearch: select:Edit,Read") == "Find tool Edit,Read" && label("ToolSearch: +slack") == "Find tool");
    CHECK(label("TaskList: {}") == "List tasks" && label("Glob: **/*.h") == "Glob: **/*.h" && label("Read") == "Read");
}

void usage_reports() {
    CHECK(is_cost_report("  Total cost:  $1.20\nTotal duration (API): 3s") && !is_cost_report("Total cost: $1"));
    const std::vector<Entry> t{person(" /usage \n"), tool("Bash: x"), ai("Total")};
    CHECK(answers_usage(t, 2) && !answers_usage(t, 0) && !answers_usage({person("hi"), ai("x")}, 1));
}

// A change of hide mode moves nothing that shows in both: heights laid out in one mode are the other's.
void heights_go_with_the_mode() {
    Table t;
    t.entries = {person("a"), ai("one"), bus("emma\nhi"), ai("two"), person("b")};
    t.group(false);
    t.all.laid_out(900, {{0, 80.0f}, {1, 40.0f}, {2, 120.0f}, {3, 50.0f}, {4, 80.0f}}, t.size);
    t.hidden.laid_out(900, {}, t.size);
    t.group(true);
    const ItemSource hide = t.source(true);
    CHECK(t.starts(true) == "0 1 3 4");
    CHECK(std::abs(t.hidden.height(1, hide) - (40 + 39.76f)) < 0.01f);   // the next goes on from it: a paragraph's gap
    CHECK(std::abs(t.hidden.height(2, hide) - (50 + 44.8f)) < 0.01f);

    // A view scrolled into "two" stands as far into it in the other mode.
    const float into = 12;
    const float offset = 80 + 40 + 120 + 3 * 44.8f + into;
    const auto anchor = t.all.anchor(t.source(false), offset, 0);
    CHECK(anchor && anchor->entry == 3 && std::abs(anchor->into - into) < 0.01f);
    const auto there = t.hidden.offset_of(hide, *anchor, 0);
    CHECK(there && std::abs(*there - (80 + 44.8f + 40 + 39.76f + into)) < 0.01f);
    // One into the bus message stands on what shows after it; past everything, nowhere: the view goes to its end.
    CHECK(t.hidden.offset_of(hide, {2, 5}, 0) && std::abs(*t.hidden.offset_of(hide, {2, 5}, 0) - (*there - into)) < 0.01f);
    CHECK(!t.hidden.offset_of(hide, {9, 0}, 0));
}

// An entry that comes between others leaves their heights as they were laid out.
void heights_survive_a_regrouping() {
    Table t;
    t.entries = {person("a"), ai("one"), ai("two"), person("b")};
    for (std::size_t i = 0; i < t.entries.size(); ++i) t.entries[i].entry_seq = 10 * (i + 1);
    t.group(false);
    t.all.laid_out(900, {{0, 80.0f}, {1, 40.0f}, {2, 50.0f}}, t.size);
    t.all.clear_for({10, 20, 30, 40}, t.size);
    Entry between = bus("emma\nhi");
    between.entry_seq = 25;
    t.entries.insert(t.entries.begin() + 2, between);
    t.group(false);
    const ItemSource source = t.source(false);
    CHECK(t.all.size() == 5 && std::abs(t.all.height(0, source) - (80 + 44.8f)) < 0.01f);
    CHECK(std::abs(t.all.height(1, source) - (40 + 44.8f)) < 0.01f);   // no longer a reply that goes on: an entry's gap
    CHECK(t.all[2].height == 0 && std::abs(t.all.height(3, source) - (50 + 44.8f)) < 0.01f && t.all[4].height == 0);
}

// So do a reply cut into pieces, one the server cut in two, and a run of tool lines, as long as they are what they were.
void heights_of_many_survive_a_regrouping() {
    Table t;
    t.entries = {ai(std::string(kPieceEntryBytes + 1, 'x')), person("a"), ai("one "), ai("text", true), tool("Bash: ls"),
                 tool("Bash: pwd"), person("b")};
    for (std::size_t i = 0; i < t.entries.size(); ++i) t.entries[i].entry_seq = 10 * (i + 1);
    const auto cut = [](std::size_t) {
        std::vector<PieceSpan> spans(2);
        for (auto& span : spans) span.chars = 3000;
        spans[1].gap = ItemGap::Paragraph;
        return spans;
    };
    t.group(false);
    (void)t.all.in_sight(t.source(false), true, 0, 1e6f, 0, 1, cut);
    CHECK(t.all.size() == 6);
    t.all.laid_out(900, {{0, 300.0f}, {1, 500.0f}, {2, 80.0f}, {3, 60.0f}, {4, 70.0f}, {5, 80.0f}}, t.size);
    const float before = t.all.end(t.source(false), 5);
    const auto numbers = [&] {
        std::vector<std::uint64_t> seqs;
        for (const auto& e : t.entries) seqs.push_back(e.entry_seq);
        return seqs;
    };
    t.all.clear_for(numbers(), t.size);
    Entry older = person("older");
    older.entry_seq = 1;
    t.entries.insert(t.entries.begin(), older);
    t.group(false);
    const ItemSource source = t.source(false);
    CHECK(t.all.size() == 7 && t.all[1].piece.count == 2 && t.all[2].piece.index == 1 && t.all[2].first == 1);
    CHECK(std::abs(t.all.end(source, 5) - t.all.height(0, source) - before) < 0.05f);
    CHECK(t.all[4].count == 2 && t.all[4].height > 0 && t.all[5].count == 2 && t.all[5].height > 0);
    // Another line on the run, and text on the long reply's block: guessed again, in one piece.
    t.all.clear_for(numbers(), t.size);
    Entry more = tool("Bash: id"), on = ai("more", true);
    more.entry_seq = 65;
    on.entry_seq = 15;
    t.entries.insert(t.entries.begin() + 7, more);
    t.entries.insert(t.entries.begin() + 2, on);
    t.group(false);
    CHECK(t.all.size() == 6 && t.all[1].count == 2 && t.all[1].height == 0 && t.all[4].count == 3 && t.all[4].height == 0);
    CHECK(t.all[3].height > 0 && t.all[5].height > 0);
    // Twice over before they are grouped, they are kept still; not once the look changed.
    const float person_height = t.all[5].height;
    t.all.clear_for(numbers(), t.size);
    t.all.clear_for(numbers(), t.size);
    t.group(false);
    CHECK(t.all[5].height == person_height);
    t.all.clear_for(numbers(), t.size);
    t.all.forget_heights();
    t.group(false);
    CHECK(t.all.size() == 6 && t.all[5].height == 0);
}

// Which entries still are what they were.
void what_changed() {
    std::vector<Entry> now{person("a"), ai("one"), ai("two")};
    for (std::size_t i = 0; i < now.size(); ++i) now[i].entry_seq = 10 * (i + 1);
    std::vector<EntrySign> was;
    for (const auto& e : now) was.push_back(entry_sign(e));
    using Seqs = std::vector<std::uint64_t>;
    CHECK((unchanged_entries(was, now, 3) == Seqs{10, 20, 30}));
    now[1].text = "one and more";                                      // changed
    CHECK((unchanged_entries(was, now, 3) == Seqs{10, 0, 30}));
    CHECK((unchanged_entries(was, now, 2) == Seqs{10, 0, 0}));         // the last is growing again: not whole
    now.erase(now.begin());                                            // gone
    CHECK((unchanged_entries(was, now, 2) == Seqs{0, 0, 30}));
    CHECK((unchanged_entries(was, {}, 0) == Seqs{0, 0, 0}));
    // A notice that says as much, and something else: a usage card with its new figures.
    std::vector<Entry> card(1);
    card[0].entry_seq = 10;
    card[0].kind = EntryKind::CommandNotice;
    card[0].text = "**Usage**\nWeekly 40% used";
    const auto sign = entry_sign(card[0]);
    card[0].text = "**Usage**\nWeekly 75% used";
    CHECK((unchanged_entries({sign}, card, 1) == Seqs{0}) && sign.same_entry(entry_sign(card[0])));
}

// What a guess is made of before there is a layout, and what is guessed again.
// A long reply read in one mode and then further in the other: each keeps what it laid out, and takes the rest.
void pieces_go_with_the_mode() {
    Table t;
    t.entries = {person("go"), ai(std::string(kPieceEntryBytes + 1, 'x')), person("b")};
    const auto cut = [](std::size_t) {
        std::vector<PieceSpan> spans(3);
        for (auto& span : spans) span.chars = 2000;
        return spans;
    };
    const ItemSource shown = t.source(false), hide = t.source(true);
    t.hidden.group(hide, nullptr);
    (void)t.hidden.in_sight(hide, true, 0, 1e6f, 0, 1, cut);
    t.hidden.laid_out(900, {{0, 80}, {1, 301}}, t.size);
    t.all.group(shown, &t.hidden);
    CHECK(t.all.size() == 5 && t.all[1].piece.count == 3 && t.all[2].piece.index == 1);
    CHECK(t.all[1].height == t.hidden[1].height && t.all[2].height == 0);
    t.all.laid_out(900, {{1, 299}}, t.size);
    t.hidden.laid_out(900, {{2, 302}, {3, 303}}, t.size);
    t.all.group(shown, &t.hidden);
    CHECK(t.all.size() == 5 && t.all[1].height != t.hidden[1].height);
    CHECK(t.all[2].height == t.hidden[2].height && t.all[3].height == t.hidden[3].height && t.all[3].height > 0);
}

void guesses() {
    Table t;
    t.entries = {ai(std::string(200, 'x')), person("b")};
    t.group(false);
    const ItemSource source = t.source(false);
    t.all.assume_width(900);
    CHECK(t.all.height(0, source) < 400);   // some lines, not a line a character
    t.all.laid_out(700, {}, t.size);
    t.all.assume_width(900);
    CHECK(t.all.width() == 700);            // a layout's stands
    // An entry that changed is laid out again: its old height is not kept for it.
    t.all.laid_out(700, {{0, 77.0f}, {1, 80.0f}}, t.size);
    t.all.clear_for({0, 2}, t.size);
    t.entries[0].entry_seq = 1;
    t.entries[1].entry_seq = 2;
    t.group(false);
    CHECK(t.all[0].height == 0 && t.all[1].height > 0);
    // A game that gives no sizes still has only what is in sight laid out.
    Table bare;
    bare.size = ItemSizes{};
    for (int i = 0; i < 10000; ++i) bare.entries.push_back(person("x"));
    auto& items = bare.group(false);
    const auto sight = items.in_sight(bare.source(false), true, 0, 780, 0, 1, {});
    CHECK(sight.end - sight.first <= 2 * 780);
}

void only_what_is_in_sight() {
    Table t;
    for (int i = 0; i < 10000; ++i) t.entries.push_back(i % 2 != 0 ? ai("line") : person("line"));
    auto& items = t.group(true);
    items.laid_out(900, {}, t.size);
    CHECK(items.size() == 10000);
    const ItemSource source = t.source(true);
    float total = 0;
    for (std::size_t i = 0; i < items.size(); ++i) total += items.height(i, source);
    std::uint64_t frame = 1;
    for (const bool at_end : {true, false}) {
        const auto sight = items.in_sight(source, at_end, total / 2, 780, 0, frame++, {});
        const std::size_t shown = sight.end - sight.first;
        CHECK(shown >= 6 && shown < 40);
        float declared = 0;
        for (std::size_t i = sight.first; i < sight.end; ++i) declared += items.height(i, source);
        CHECK(std::abs(sight.above + declared + sight.below - total) < total * 1e-3f);   // the scroll covers it all
        CHECK(at_end ? sight.end == items.size() : sight.above <= total / 2 - 780 && sight.below > 0);
    }
    // The content shrank under the view: the last item stands, and the room above it is the ones' before it.
    const auto past = items.in_sight(source, false, total * 2, 780, 0, frame, {});
    CHECK(past.first == items.size() - 1 && past.end == items.size() && past.below == 0);
    CHECK(std::abs(past.above + items.height(past.first, source) - total) < total * 1e-3f);
}

// The overscan takes on so much new text a frame, and keeps what the last frame had.
void the_overscan_fills_over_frames() {
    Table t;
    for (int i = 0; i < 60; ++i) t.entries.push_back(ai(std::string(1500, 'x')));
    auto& items = t.group(true);
    items.laid_out(900, {}, t.size);
    const ItemSource source = t.source(true);
    const auto first = items.in_sight(source, true, 0, 6000, 0, 10, {});
    const auto second = items.in_sight(source, true, 0, 6000, 0, 11, {});
    CHECK(second.first < first.first);
    const auto after_a_gap = items.in_sight(source, true, 0, 6000, 0, 20, {});
    CHECK(after_a_gap.first == first.first);
}

void a_long_reply_is_cut_in_sight() {
    Table t;
    t.entries = {person("go"), ai(std::string(kPieceEntryBytes + 1, 'x')), person("thanks")};
    int cuts = 0;
    const auto cut = [&](std::size_t entry_at) {
        ++cuts;
        CHECK(entry_at == 1);
        std::vector<PieceSpan> spans(3);
        spans[1].gap = ItemGap::Paragraph;
        spans[2].gap = ItemGap::Flush;
        for (auto& span : spans) span.chars = 2000;
        return spans;
    };
    auto& items = t.group(false);
    CHECK(items.size() == 3 && items[1].piece.count == 0);
    (void)items.in_sight(t.source(false), true, 0, 5000, 0, 1, cut);
    CHECK(cuts == 1 && items.size() == 5 && items[2].piece.index == 1 && items[3].piece.count == 3 && items[4].first == 2);
    CHECK(items.gap_above(2, t.size) == t.size.line_pitch && items.gap_above(3, t.size) == 0);
    (void)items.in_sight(t.source(false), true, 0, 5000, 0, 2, cut);
    CHECK(cuts == 1);   // once
    // What goes on its block makes it one text again.
    t.entries = {person("go"), ai(std::string(kPieceEntryBytes + 1, 'x'))};
    t.all.clear();
    t.group(false);
    (void)t.all.in_sight(t.source(false), true, 0, 5000, 0, 3, cut);
    CHECK(t.all.size() == 4);
    t.entries.push_back(ai("more", true));
    t.group(false);
    CHECK(t.all.size() == 2 && t.all[1].count == 2 && t.all[1].piece.count == 1 && t.all[1].chars == 6004);
    // An entry with nothing to cut is whole from then on.
    t.entries = {ai(std::string(kPieceEntryBytes + 1, 'x'))};
    t.all.clear();
    t.group(false);
    (void)t.all.in_sight(t.source(false), true, 0, 5000, 0, 4, [](std::size_t) { return std::vector<PieceSpan>(1); });
    CHECK(t.all.size() == 1 && t.all[0].piece.count == 1);
}

}  // namespace

int main() {
    runs_are_one_bubble();
    tool_lines_are_one_group();
    a_cut_reply_is_one_text();
    folded_peer_talk_shows_nothing();
    what_an_entry_shows();
    tool_labels();
    usage_reports();
    heights_go_with_the_mode();
    heights_survive_a_regrouping();
    heights_of_many_survive_a_regrouping();
    pieces_go_with_the_mode();
    guesses();
    what_changed();
    only_what_is_in_sight();
    the_overscan_fills_over_frames();
    a_long_reply_is_cut_in_sight();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("transcript items: all passed");
    return 0;
}
