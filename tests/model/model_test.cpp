// Unit tests of nexus::Model. Logic only: no time, no sockets, no network, no files.
//
//   model_test            runs every case
//   model_test <case>     runs one, by hand (ctest runs them all as the one test model_unit)

#include "model.h"

#include "cursor.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

using nexus::Entry;
using nexus::EntryKind;
using nexus::AIInfo;
using nexus::Model;
using nexus::Tab;

int failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                            \
        }                                                                          \
    } while (0)

const std::size_t kHuge = std::numeric_limits<std::size_t>::max();

std::vector<AIInfo> three() {
    return {{"ada", "m1"}, {"bo", "m2"}, {"cy", "m3"}};
}

bool same_entry(const Entry& a, const Entry& b) {
    return a.kind == b.kind && a.text == b.text;
}

bool same_tab(const Tab& a, const Tab& b) {
    if (a.id != b.id || a.kind != b.kind || a.name != b.name || a.model != b.model || a.draft != b.draft ||
            a.queue != b.queue || a.transcript.size() != b.transcript.size())
        return false;
    for (std::size_t k = 0; k < a.transcript.size(); ++k) {
        if (!same_entry(a.transcript[k], b.transcript[k]))
            return false;
    }
    return true;
}

// every observable part of two models is equal
bool same(const Model& a, const Model& b) {
    if (a.tab_count() != b.tab_count() || a.active() != b.active())
        return false;
    for (std::size_t j = 0; j < a.tab_count(); ++j) {
        if (!same_tab(a.tab(j), b.tab(j)))
            return false;
    }
    return true;
}

void construct_one_tab_per_ai_in_order() {
    Model m(three());
    CHECK(m.tab_count() == 3);
    CHECK(m.active() == 0);
    CHECK(m.tab(0).name == "ada" && m.tab(0).model == "m1");
    CHECK(m.tab(1).name == "bo" && m.tab(1).model == "m2");
    CHECK(m.tab(2).name == "cy" && m.tab(2).model == "m3");
    for (std::size_t j = 0; j < 3; ++j) {
        CHECK(m.tab(j).transcript.empty());
        CHECK(m.tab(j).draft.empty());
        CHECK(m.tab(j).queue.empty());
    }
}

void empty_ai_list_refuses_everything() {
    Model m({});
    CHECK(m.tab_count() == 0);
    CHECK(m.active() == 0);
    CHECK(!m.select_tab(0));
    CHECK(!m.set_draft(0, "hi"));
    CHECK(!m.send(0));
    CHECK(!m.queue(0));
    CHECK(!m.append(0, Entry{EntryKind::AI, "x"}));
    CHECK(!m.move_tab(0, 0));
    CHECK(m.tab_count() == 0);
    CHECK(m.active() == 0);
}

void select_in_range_changes_only_active() {
    Model m(three());
    m.set_draft(0, "keep");
    m.append(1, Entry{EntryKind::AI, "hello"});
    Model before = m;
    CHECK(m.select_tab(2));
    CHECK(m.active() == 2);
    CHECK(same_tab(m.tab(0), before.tab(0)));
    CHECK(same_tab(m.tab(1), before.tab(1)));
    CHECK(same_tab(m.tab(2), before.tab(2)));
    CHECK(m.select_tab(2)); // selecting the active tab is in range: true, and nothing changes
    CHECK(m.active() == 2);
    CHECK(m.select_tab(0));
    CHECK(m.active() == 0);
}

void select_out_of_range_changes_nothing() {
    Model m(three());
    m.select_tab(1);
    Model before = m;
    CHECK(!m.select_tab(3));
    CHECK(!m.select_tab(4));
    CHECK(!m.select_tab(kHuge));
    CHECK(same(m, before));
}

void set_draft_changes_only_that_draft() {
    Model m(three());
    Model before = m;
    CHECK(m.set_draft(1, "hello"));
    CHECK(m.tab(1).draft == "hello");
    CHECK(m.active() == 0);
    CHECK(same_tab(m.tab(0), before.tab(0)));
    CHECK(same_tab(m.tab(2), before.tab(2)));
    CHECK(m.set_draft(1, "")); // clearing is a write like any other
    CHECK(m.tab(1).draft.empty());
}

void set_draft_out_of_range_changes_nothing() {
    Model m(three());
    m.set_draft(0, "a");
    Model before = m;
    CHECK(!m.set_draft(3, "x"));
    CHECK(!m.set_draft(kHuge, "x"));
    CHECK(same(m, before));
}

void send_appends_person_and_clears_that_draft() {
    Model m(three());
    m.set_draft(1, "hello there");
    m.set_draft(2, "other");
    CHECK(m.send(1));
    CHECK(m.tab(1).transcript.size() == 1);
    CHECK(same_entry(m.tab(1).transcript[0], Entry{EntryKind::Person, "hello there"}));
    CHECK(m.tab(1).draft.empty());
    CHECK(m.tab(2).draft == "other");
    CHECK(m.tab(2).transcript.empty());
    CHECK(m.tab(0).transcript.empty());
    CHECK(m.active() == 0); // the named tab, not the active one
    for (std::size_t j = 0; j < 3; ++j)
        CHECK(m.tab(j).queue.empty()); // a send never touches a queue
}

void queue_appends_to_that_tabs_queue_not_the_transcript() {
    Model m(three());
    m.append(1, Entry{EntryKind::AI, "earlier"});
    m.set_draft(2, "other");
    m.set_draft(1, "later");
    CHECK(m.queue(1));
    m.set_draft(1, "after that");
    CHECK(m.queue(1));
    CHECK((m.tab(1).queue == std::vector<std::string>{"later", "after that"})); // in order
    CHECK(m.tab(1).draft.empty());
    CHECK(m.tab(1).transcript.size() == 1);   // the transcript is as it was
    CHECK(same_entry(m.tab(1).transcript[0], Entry{EntryKind::AI, "earlier"}));
    CHECK(m.tab(0).queue.empty() && m.tab(2).queue.empty());
    CHECK(m.tab(2).draft == "other");
    CHECK(m.active() == 0);
}

void only_queue_touches_a_queue() {
    Model m(three());
    m.set_draft(0, "held");
    m.queue(0);
    const std::vector<std::string> held = m.tab(0).queue;
    m.set_draft(0, "now");
    m.send(0);
    m.append(0, Entry{EntryKind::AI, "reply"});
    m.select_tab(2);
    m.set_draft(0, "draft");
    CHECK(m.tab(0).queue == held);
}

void take_queued_takes_the_oldest_only() {
    Model m(three());
    m.set_draft(1, "first");
    m.queue(1);
    m.set_draft(1, "second");
    m.queue(1);
    m.set_draft(0, "other");
    m.queue(0);
    m.set_draft(1, "draft stays");
    CHECK(m.take_queued(1));
    CHECK((m.tab(1).queue == std::vector<std::string>{"second"}));
    CHECK(m.tab(1).draft == "draft stays");
    CHECK(m.tab(1).transcript.empty());       // the mirror shows the delivered prompt; take only leaves the queue
    CHECK((m.tab(0).queue == std::vector<std::string>{"other"}));
    CHECK(m.active() == 0);
    CHECK(m.take_queued(1));
    CHECK(m.tab(1).queue.empty());
}

void take_queued_refusals_change_nothing() {
    Model m(three());
    Model before = m;
    CHECK(!m.take_queued(1));                   // an empty queue
    CHECK(!m.take_queued(3));                   // past the tabs
    CHECK(!m.take_queued(kHuge));
    CHECK(same(m, before));
    const std::size_t terminal = m.tab_count();
    m.add_terminal();
    before = m;
    CHECK(!m.take_queued(terminal));            // a terminal's tab has no queue
    CHECK(same(m, before));
}

void send_keeps_surrounding_whitespace() {
    Model m(three());
    m.set_draft(0, "  hi\n");
    CHECK(m.send(0));
    CHECK(m.tab(0).transcript[0].text == "  hi\n");
}

void whitespace_drafts_are_refused() {
    const std::vector<std::string> blanks = {"", " ", "\t", "\n", "\r", "\f", "\v", " \t\n\r\f\v  "};
    for (const std::string& b : blanks) {
        Model m(three());
        m.set_draft(1, b);
        Model before = m;
        CHECK(!m.send(1));
        CHECK(!m.queue(1));
        CHECK(same(m, before)); // the draft stays as it was
    }
}

void non_ascii_whitespace_is_text() {
    // Only ASCII whitespace counts as whitespace; a no-break space (U+00A0) is text.
    Model m(three());
    m.set_draft(0, "\xC2\xA0");
    CHECK(m.send(0));
    // a single non-whitespace byte among whitespace is text
    m.set_draft(0, " \t.\n");
    CHECK(m.queue(0));
    CHECK(m.tab(0).transcript.size() == 1);
    CHECK(m.tab(0).queue.size() == 1);
}

void send_out_of_range_changes_nothing() {
    Model m(three());
    m.set_draft(2, "hi");
    Model before = m;
    CHECK(!m.send(3));
    CHECK(!m.queue(3));
    CHECK(!m.send(kHuge));
    CHECK(!m.queue(kHuge));
    CHECK(same(m, before));
}

void append_adds_that_entry_to_that_tab() {
    Model m(three());
    m.set_draft(2, "draft stays");
    CHECK(m.append(2, Entry{EntryKind::AI, "reply"}));
    CHECK(m.append(2, Entry{EntryKind::Notice, ""}));
    CHECK(m.append(2, Entry{EntryKind::Person, " "})); // append takes any entry; only send and queue refuse whitespace
    CHECK(m.tab(2).transcript.size() == 3);
    CHECK(same_entry(m.tab(2).transcript[0], Entry{EntryKind::AI, "reply"}));
    CHECK(same_entry(m.tab(2).transcript[1], Entry{EntryKind::Notice, ""}));
    CHECK(same_entry(m.tab(2).transcript[2], Entry{EntryKind::Person, " "}));
    CHECK(m.tab(2).draft == "draft stays");
    CHECK(m.tab(0).transcript.empty() && m.tab(1).transcript.empty());
}

void append_out_of_range_changes_nothing() {
    Model m(three());
    Model before = m;
    CHECK(!m.append(3, Entry{EntryKind::AI, "x"}));
    CHECK(!m.append(kHuge, Entry{EntryKind::AI, "x"}));
    CHECK(same(m, before));
}

void transcripts_only_grow() {
    Model m(three());
    m.set_draft(0, "one");
    m.send(0);
    m.append(0, Entry{EntryKind::AI, "two"});
    m.set_draft(0, "three");
    m.queue(0);
    const std::vector<Entry> first(m.tab(0).transcript);
    m.set_draft(0, "four");
    m.send(0);
    m.select_tab(1);
    m.set_draft(0, " ");
    m.send(0);
    m.queue(0);
    CHECK(m.tab(0).transcript.size() == 3);
    for (std::size_t k = 0; k < first.size(); ++k)
        CHECK(same_entry(m.tab(0).transcript[k], first[k]));
    CHECK(same_entry(m.tab(0).transcript[2], Entry{EntryKind::Person, "four"}));
    CHECK((m.tab(0).queue == std::vector<std::string>{"three"}));
}

void large_transcript_keeps_order() {
    Model m({{"ada", "m1"}, {"bo", "m2"}});
    const std::size_t n = 100000;
    for (std::size_t k = 0; k < n; ++k) {
        if (k % 2 == 0) {
            m.set_draft(0, std::to_string(k));
            CHECK(m.send(0));
        } else {
            CHECK(m.append(0, Entry{EntryKind::AI, std::to_string(k)}));
        }
    }
    CHECK(m.tab(0).transcript.size() == n);
    bool ordered = true;
    for (std::size_t k = 0; k < n; ++k) {
        const Entry& e = m.tab(0).transcript[k];
        ordered = ordered && e.text == std::to_string(k) && e.kind == (k % 2 == 0 ? EntryKind::Person : EntryKind::AI);
    }
    CHECK(ordered);
    CHECK(m.tab(1).transcript.empty());
}

void large_draft_round_trips() {
    Model m(three());
    std::string big(1 << 20, 'x');
    big[12345] = '\0'; // embedded NUL is text, not an end
    CHECK(m.set_draft(0, big));
    CHECK(m.tab(0).draft == big);
    CHECK(m.send(0));
    CHECK(m.tab(0).transcript[0].text == big);
}

// the AIs' names in tab order, joined by spaces
std::string names(const Model& m) {
    std::string out;
    for (std::size_t j = 0; j < m.tab_count(); ++j)
        out += (j ? " " : "") + m.tab(j).name;
    return out;
}

std::vector<AIInfo> aisOne() {
    return {{"ada", "m1"}};
}

std::vector<AIInfo> five() {
    return {{"a", "m"}, {"b", "m"}, {"c", "m"}, {"d", "m"}, {"e", "m"}};
}

void construct_gives_each_tab_its_ais_id() {
    Model m(three());
    for (std::size_t j = 0; j < 3; ++j)
        CHECK(m.tab(j).id == j);
}

void move_first_to_last_and_last_to_first() {
    Model m(five());
    CHECK(m.move_tab(0, 4));
    CHECK(names(m) == "b c d e a");
    CHECK(m.move_tab(4, 0));
    CHECK(names(m) == "a b c d e");
    CHECK(m.move_tab(4, 0));
    CHECK(names(m) == "e a b c d");
}

void move_shifts_the_tabs_between() {
    Model m(five());
    CHECK(m.move_tab(1, 3));    // b to position 3: c and d shift left
    CHECK(names(m) == "a c d b e");
    CHECK(m.move_tab(3, 1));    // and back
    CHECK(names(m) == "a b c d e");
    CHECK(m.move_tab(3, 0));    // d to the front: a, b, c shift right
    CHECK(names(m) == "d a b c e");
}

void move_adjacent_swaps() {
    Model m(three());
    CHECK(m.move_tab(0, 1));
    CHECK(names(m) == "bo ada cy");
    CHECK(m.move_tab(2, 1));
    CHECK(names(m) == "bo cy ada");
    CHECK(m.move_tab(1, 2));
    CHECK(names(m) == "bo ada cy");
}

void move_to_itself_is_true_and_changes_nothing() {
    Model m(three());
    m.set_draft(1, "x");
    m.select_tab(1);
    Model before = m;
    for (std::size_t j = 0; j < 3; ++j)
        CHECK(m.move_tab(j, j));
    CHECK(same(m, before));
}

// Everything a tab holds goes with it: id, name, model, transcript, draft and queue.
void move_carries_everything_the_tab_holds() {
    Model m(three());
    for (std::size_t j = 0; j < 3; ++j) {
        m.append(j, Entry{EntryKind::AI, "reply " + std::to_string(j)});
        m.set_draft(j, "held " + std::to_string(j));
        m.queue(j);
        m.set_draft(j, "draft " + std::to_string(j));
    }
    const Model before = m;
    CHECK(m.move_tab(2, 0));
    CHECK(same_tab(m.tab(0), before.tab(2)));
    CHECK(same_tab(m.tab(1), before.tab(0)));
    CHECK(same_tab(m.tab(2), before.tab(1)));
    // and operations by position now address the AI standing there
    CHECK(m.send(0));
    CHECK(m.tab(0).name == "cy" && m.tab(0).transcript.back().text == "draft 2");
    CHECK(before.tab(0).transcript.size() == m.tab(1).transcript.size());
}

// The active tab stays the same AI, wherever it moves and whatever moves around it.
void move_keeps_the_active_ai() {
    for (std::size_t from = 0; from < 5; ++from) {
        for (std::size_t to = 0; to < 5; ++to) {
            for (std::size_t a = 0; a < 5; ++a) {
                Model m(five());
                m.select_tab(a);
                const std::size_t id = m.tab(a).id;
                CHECK(m.move_tab(from, to));
                CHECK(m.tab(m.active()).id == id);
            }
        }
    }
}

void repeated_moves_are_a_permutation() {
    Model m(five());
    m.select_tab(2);
    const std::size_t moves[][2] = {{0, 4}, {3, 1}, {4, 0}, {2, 2}, {1, 3}, {0, 1}, {4, 2}, {2, 0}, {1, 4}};
    for (const auto& mv : moves)
        CHECK(m.move_tab(mv[0], mv[1]));
    std::vector<bool> seen(5, false);
    for (std::size_t j = 0; j < 5; ++j) {
        CHECK(m.tab(j).id < 5 && !seen[m.tab(j).id]);
        seen[m.tab(j).id] = true;
        CHECK(m.tab(j).name == std::string(1, char('a' + m.tab(j).id)));
    }
    CHECK(m.tab(m.active()).name == "c");
}

void move_out_of_range_changes_nothing() {
    Model m(three());
    m.set_draft(0, "a");
    m.select_tab(2);
    Model before = m;
    CHECK(!m.move_tab(3, 0));
    CHECK(!m.move_tab(0, 3));
    CHECK(!m.move_tab(3, 3));
    CHECK(!m.move_tab(kHuge, 0));
    CHECK(!m.move_tab(0, kHuge));
    CHECK(!m.move_tab(kHuge, kHuge));
    CHECK(same(m, before));
}

void move_with_one_tab_or_none() {
    Model one({{"ada", "m1"}});
    one.set_draft(0, "x");
    Model before = one;
    CHECK(one.move_tab(0, 0));
    CHECK(!one.move_tab(0, 1));
    CHECK(!one.move_tab(1, 0));
    CHECK(same(one, before));
    Model none({});
    CHECK(!none.move_tab(0, 0));
    CHECK(!none.move_tab(kHuge, kHuge));
    CHECK(none.tab_count() == 0 && none.active() == 0);
}

// ---- Terminal tabs ----

using nexus::TabKind;

// the tabs' ids in order, joined by spaces
std::string ids(const Model& m) {
    std::string out;
    for (std::size_t j = 0; j < m.tab_count(); ++j)
        out += (j ? " " : "") + std::to_string(m.tab(j).id);
    return out;
}

void add_terminal_appends_selects_and_returns_a_new_id() {
    Model m(three());
    m.set_draft(1, "kept");
    const Model before = m;
    CHECK(m.add_terminal() == 3);
    CHECK(m.tab_count() == 4);
    CHECK(m.active() == 3);
    CHECK(m.tab(3).id == 3 && m.tab(3).kind == TabKind::Terminal);
    CHECK(m.tab(3).name.empty() && m.tab(3).transcript.empty() && m.tab(3).draft.empty() && m.tab(3).queue.empty());
    for (std::size_t j = 0; j < 3; ++j)
        CHECK(same_tab(m.tab(j), before.tab(j)));
    CHECK(m.add_terminal() == 4);
    CHECK(ids(m) == "0 1 2 3 4" && m.active() == 4);
}

void ids_are_never_reused() {
    Model m(three());
    CHECK(m.add_terminal() == 3);
    CHECK(m.add_terminal() == 4);
    CHECK(m.close_tab(4));
    CHECK(m.close_tab(3));
    CHECK(m.add_terminal() == 5);
    CHECK(ids(m) == "0 1 2 5");
    Model none({});
    CHECK(none.add_terminal() == 0);
    CHECK(none.close_tab(0));
    CHECK(none.add_terminal() == 1);
}

void close_refuses_a_ai_and_out_of_range() {
    Model m(three());
    m.add_terminal();
    m.set_draft(0, "x");
    m.select_tab(1);
    const Model before = m;
    CHECK(!m.close_tab(0));
    CHECK(!m.close_tab(2));
    CHECK(!m.close_tab(4));
    CHECK(!m.close_tab(kHuge));
    CHECK(same(m, before));
}

void close_removes_exactly_that_tab() {
    Model m(aisOne());
    m.add_terminal();   // id 1
    m.add_terminal();   // id 2
    m.add_terminal();   // id 3
    m.select_tab(0);
    CHECK(m.close_tab(2));
    CHECK(ids(m) == "0 1 3");
    CHECK(m.active() == 0);   // another tab was active: it stays active
    m.select_tab(2);          // id 3
    CHECK(m.close_tab(1));
    CHECK(ids(m) == "0 3");
    CHECK(m.active() == 1 && m.tab(1).id == 3);   // the active tab, shifted left with it
}

std::string history(const Model& m) {
    std::string out;
    for (std::size_t id : m.selection_history())
        out += (out.empty() ? "" : " ") + std::to_string(id);
    return out;
}

void close_active_goes_back_to_the_tab_selected_before() {
    Model m(aisOne());
    m.add_terminal();   // 1
    m.add_terminal();   // 2
    m.add_terminal();   // 3
    m.select_tab(2);    // id 2, in the middle
    CHECK(history(m) == "0 1 3 2");
    CHECK(m.close_tab(2));
    CHECK(ids(m) == "0 1 3" && m.active() == 2 && m.tab(2).id == 3);   // id 3 was selected before it
    CHECK(m.close_tab(2));
    CHECK(ids(m) == "0 1" && m.active() == 1);
    CHECK(m.close_tab(1));
    CHECK(ids(m) == "0" && m.active() == 0 && history(m) == "0");
    Model none({});
    none.add_terminal();
    CHECK(none.close_tab(0));
    CHECK(none.tab_count() == 0 && none.active() == 0 && history(none).empty());   // none left
}

// The owner's case: AI, terminal, dashboard, terminal; each close goes back to the tab selected before, whatever its
// kind and wherever it stands, not to the tab beside it.
void close_goes_back_across_kinds() {
    Model m(three(), {"sprint"});   // sprint 3, then AIs 0 1 2
    CHECK(history(m) == "3");
    m.select_tab(1);          // AI ada, id 0
    m.add_terminal();         // terminal 1, id 4, at 4
    m.select_tab(0);          // the dashboard
    m.add_terminal();         // terminal 2, id 5, at 5
    CHECK(history(m) == "0 4 3 5");
    CHECK(m.close_tab(5));
    CHECK(m.active() == 0 && m.tab(0).kind == TabKind::Dashboard);   // not AI cy, beside it
    CHECK(m.select_tab(4));
    CHECK(m.close_tab(4));
    CHECK(m.active() == 0);   // the dashboard again: selected after ada
    CHECK(history(m) == "0 3");
    m.add_terminal();         // id 6
    m.select_tab(1);          // ada again
    CHECK(m.select_tab(4));   // the terminal
    CHECK(history(m) == "3 0 6");
    CHECK(m.close_tab(4));
    CHECK(m.active() == 1 && m.tab(1).id == 0);   // ada, selected last before it
}

// A closed tab is skipped: it left the history when it closed.
void close_skips_closed_tabs() {
    Model m(aisOne());
    m.add_terminal();   // 1
    m.add_terminal();   // 2
    m.add_terminal();   // 3
    m.select_tab(1);
    m.select_tab(2);
    m.select_tab(3);
    CHECK(history(m) == "0 1 2 3");
    CHECK(m.close_tab(2));    // id 2, not active
    CHECK(m.active() == 2 && m.tab(2).id == 3);   // the active tab stays, shifted left
    CHECK(history(m) == "0 1 3");
    CHECK(m.close_tab(2));    // id 3, active
    CHECK(m.active() == 1 && m.tab(1).id == 1);   // id 2 closed: back to id 1
}

// select puts its tab's id at the end and nowhere else; a refused select, set_draft, send, queue, append and move leave
// the history as it was; the history's last id is the active tab's.
void history_follows_selection_only() {
    Model m(three(), {"sprint"});
    m.add_terminal();         // id 4
    CHECK(history(m) == "3 4");
    m.select_tab(2);          // id 1
    m.select_tab(0);
    m.select_tab(2);
    CHECK(history(m) == "4 3 1");
    CHECK(!m.select_tab(5) && !m.select_tab(kHuge));
    m.set_draft(2, "hi");
    m.send(2);
    m.set_draft(2, "later");
    m.queue(2);
    m.append(2, Entry{EntryKind::AI, "ok"});
    CHECK(m.move_tab(2, 1));
    CHECK(history(m) == "4 3 1");
    CHECK(m.tab(m.active()).id == m.selection_history().back());
    CHECK(m.select_tab(m.active()));   // selecting the active tab again changes nothing
    CHECK(history(m) == "4 3 1");
    Model none({});
    CHECK(history(none).empty());
    Model aisOnly(three());
    CHECK(history(aisOnly) == "0");
}

void a_terminal_takes_no_text() {
    Model m(three());
    m.set_draft(0, "ai's");
    m.add_terminal();
    const Model before = m;
    CHECK(!m.set_draft(3, "hi"));
    CHECK(!m.send(3));
    CHECK(!m.queue(3));
    CHECK(!m.append(3, Entry{EntryKind::AI, "x"}));
    CHECK(same(m, before));
    CHECK(m.select_tab(3) && m.select_tab(0));   // select treats every kind alike
}

void moves_stay_in_their_zone() {
    Model m(three());
    m.add_terminal();   // 3
    m.add_terminal();   // 4
    m.select_tab(1);
    const Model before = m;
    CHECK(!m.move_tab(3, 0));   // a terminal before an AI
    CHECK(!m.move_tab(4, 2));   // a terminal between AIs
    CHECK(!m.move_tab(0, 3));   // an AI behind a terminal
    CHECK(!m.move_tab(2, 4));
    CHECK(same(m, before));
    CHECK(m.move_tab(4, 3));    // terminals among themselves
    CHECK(ids(m) == "0 1 2 4 3");
    CHECK(m.move_tab(0, 2));    // AIs among themselves
    CHECK(ids(m) == "1 2 0 4 3");
    CHECK(m.tab(m.active()).id == 1);
}

// ---- Dashboards (Window.tla Init, AddBoard, RemoveBoard) ----

using Names = std::vector<std::string>;

// The dashboards stand first, in the list's order, with the ids after the AIs'; then the AIs, with theirs. The first tab
// is active and the history. With none, the AIs alone; with neither, no tab.
void dashboards_stand_first_in_order_with_the_ais_after() {
    Model none(three(), Names{});
    CHECK(ids(none) == "0 1 2" && history(none) == "0");
    Model one(three(), Names{"sprint"});
    CHECK(ids(one) == "3 0 1 2" && one.active() == 0 && history(one) == "3");
    CHECK(one.tab(0).kind == TabKind::Dashboard && one.tab(0).name == "sprint");
    CHECK(one.tab(0).model.empty() && one.tab(0).transcript.empty() && one.tab(0).draft.empty() &&
          one.tab(0).queue.empty());
    CHECK(one.tab(1).kind == TabKind::AI && one.tab(1).name == "ada" && one.tab(3).name == "cy");
    Model several(three(), Names{"sprint", "fleet", "CI runs"});
    CHECK(ids(several) == "3 4 5 0 1 2" && names(several) == "sprint fleet CI runs ada bo cy");
    CHECK(several.tab(2).kind == TabKind::Dashboard && several.tab(3).kind == TabKind::AI);
    CHECK(several.add_terminal() == 6);   // the ids go on after the dashboards'
    Model boardsOnly({}, Names{"a", "b"});
    CHECK(ids(boardsOnly) == "0 1" && history(boardsOnly) == "0");
    Model neither({}, Names{});
    CHECK(neither.tab_count() == 0 && history(neither).empty());
}

// An empty name, or one given before, makes no tab, and takes no id.
void constructor_skips_empty_and_repeated_dashboard_names() {
    Model m({{"ada", "m1"}}, Names{"", "sprint", "fleet", "sprint", ""});
    CHECK(ids(m) == "1 2 0" && names(m) == "sprint fleet ada");
    CHECK(m.add_terminal() == 3);
}

void dashboard_takes_no_text() {
    Model m(three(), Names{"sprint", "fleet"});
    m.set_draft(2, "ada's");
    const Model before = m;
    for (std::size_t i : {0u, 1u}) {
        CHECK(!m.set_draft(i, "hi"));
        CHECK(!m.send(i));
        CHECK(!m.queue(i));
        CHECK(!m.take_queued(i));
        CHECK(!m.append(i, Entry{EntryKind::AI, "x"}));
    }
    CHECK(same(m, before));
    CHECK(m.send(2));   // the AI after them still sends
}

// The dashboards move among themselves, and nothing moves into or out of their zone.
void dashboards_move_only_among_themselves() {
    Model one(three(), Names{"sprint"});
    one.add_terminal();   // 4
    one.select_tab(2);
    const Model before = one;
    CHECK(!one.move_tab(0, 1));   // dragged onto an AI
    CHECK(!one.move_tab(0, 4));   // onto a terminal
    CHECK(!one.move_tab(1, 0));   // an AI dropped in front of it
    CHECK(!one.move_tab(4, 0));   // a terminal dropped in front of it
    CHECK(same(one, before));
    CHECK(one.move_tab(0, 0));    // onto itself: in its zone, and nothing changes
    CHECK(same(one, before));
    Model m(three(), Names{"sprint", "fleet", "CI runs"});
    CHECK(m.select_tab(4));       // AI bo
    CHECK(!m.move_tab(2, 3));     // the last dashboard onto the first AI
    CHECK(!m.move_tab(3, 2));
    CHECK(m.move_tab(0, 2));      // the first dashboard to the zone's end
    CHECK(names(m) == "fleet CI runs sprint ada bo cy" && ids(m) == "4 5 3 0 1 2");
    CHECK(m.tab(m.active()).name == "bo");
    CHECK(m.select_tab(1) && m.move_tab(2, 0));   // the active dashboard is carried
    CHECK(names(m) == "sprint fleet CI runs ada bo cy" && m.active() == 2 && m.tab(2).name == "CI runs");
}

void dashboard_never_closes() {
    Model m(three(), Names{"sprint", "fleet"});
    const Model before = m;
    CHECK(!m.close_tab(0) && !m.close_tab(1));
    CHECK(same(m, before));
    CHECK(m.add_terminal() == 5);   // the first id after the AIs' and the dashboards'
    CHECK(m.add_terminal() == 6);
    CHECK(m.close_tab(6) && m.close_tab(5));
    CHECK(ids(m) == "3 4 0 1 2" && m.active() == 0);   // back to the dashboard selected before both terminals
    CHECK(!m.close_tab(0));
}

void dashboard_alone_without_ais() {
    Model m({}, Names{"sprint"});
    CHECK(m.tab_count() == 1 && m.tab(0).kind == TabKind::Dashboard && m.tab(0).id == 0 && m.active() == 0);
    CHECK(m.add_terminal() == 1);
    CHECK(ids(m) == "0 1" && m.active() == 1);
    CHECK(m.close_tab(1));
    CHECK(ids(m) == "0" && m.active() == 0);   // closing the last terminal leaves the dashboard active
    CHECK(!m.close_tab(0) && !m.set_draft(0, "x") && m.select_tab(0));
}

// A dashboard's tab goes at the end of the dashboards' zone, before every AI and terminal, with a new id, holding
// nothing; the active tab stays active, wherever it now stands, and the history is untouched.
void add_dashboard_goes_to_the_end_of_the_dashboards() {
    Model m(three(), Names{"sprint"});
    CHECK(m.add_terminal() == 4);
    CHECK(m.select_tab(2));                 // AI bo, id 1
    CHECK(history(m) == "3 4 1");
    CHECK(m.add_dashboard("fleet"));
    CHECK(ids(m) == "3 5 0 1 2 4" && names(m) == "sprint fleet ada bo cy ");
    CHECK(m.tab(1).kind == TabKind::Dashboard && m.tab(1).model.empty() && m.tab(1).transcript.empty());
    CHECK(m.tab(1).draft.empty() && m.tab(1).queue.empty());
    CHECK(m.active() == 3 && m.tab(3).id == 1);   // bo, shifted right
    CHECK(history(m) == "3 4 1");
    CHECK(m.select_tab(0));                 // a dashboard before the new one's place stays where it is
    CHECK(m.add_dashboard("CI runs"));
    CHECK(ids(m) == "3 5 6 0 1 2 4" && m.active() == 0);
    CHECK(m.select_tab(6));                 // the terminal, at the strip's end, shifted right
    CHECK(m.add_dashboard("notes"));
    CHECK(ids(m) == "3 5 6 7 0 1 2 4" && m.active() == 7);
    CHECK(m.add_terminal() == 8);           // the ids go on after the dashboard's
    Model none(three());                    // with no dashboard, it stands first
    CHECK(none.select_tab(1) && none.add_dashboard("sprint"));
    CHECK(ids(none) == "3 0 1 2" && none.active() == 2 && history(none) == "0 1");
}

// The first tab in an empty strip is active, and the history.
void add_dashboard_to_an_empty_strip_selects_it() {
    Model m({});
    CHECK(m.add_dashboard("sprint"));
    CHECK(m.tab_count() == 1 && m.active() == 0 && m.tab(0).id == 0 && history(m) == "0");
    CHECK(m.add_dashboard("fleet"));
    CHECK(ids(m) == "0 1" && m.active() == 0 && history(m) == "0");
    CHECK(m.add_ai({"ada", ""}));
    CHECK(m.add_dashboard("CI runs"));      // before the AI
    CHECK(ids(m) == "0 1 3 2" && m.active() == 0 && history(m) == "0");
}

// An empty name and a name a dashboard's tab has are refused; an AI's name is not a dashboard's.
void add_dashboard_refuses_an_empty_or_standing_name() {
    Model m(three(), Names{"sprint"});
    const Model before = m;
    CHECK(!m.add_dashboard(""));
    CHECK(!m.add_dashboard("sprint"));
    CHECK(same(m, before));
    CHECK(m.add_dashboard("ada"));          // AI ada's name, on a dashboard: a different tab
    CHECK(names(m) == "sprint ada ada bo cy");
    CHECK(!m.add_dashboard("ada"));
}

// Removing a dashboard's tab takes exactly it; the tabs after shift left; it comes back as a new tab with a new id.
void remove_dashboard_removes_exactly_that_tab() {
    Model m(three(), Names{"sprint", "fleet", "CI runs"});
    CHECK(m.set_draft(3, "ada's"));
    CHECK(m.select_tab(4));                 // bo
    CHECK(m.remove_dashboard(1));           // fleet, not active
    CHECK(ids(m) == "3 5 0 1 2" && names(m) == "sprint CI runs ada bo cy");
    CHECK(m.active() == 3 && m.tab(3).name == "bo" && history(m) == "3 1");
    CHECK(m.tab(2).draft == "ada's");
    CHECK(m.add_dashboard("fleet"));        // back: at the dashboards' end, a new id
    CHECK(ids(m) == "3 5 6 0 1 2" && names(m) == "sprint CI runs fleet ada bo cy");
}

// An active dashboard's tab removed: the tab selected before it shows, by close's rule.
void remove_active_dashboard_goes_back_to_the_tab_selected_before() {
    Model m(three(), Names{"sprint", "fleet"});
    CHECK(m.select_tab(3) && m.select_tab(1));   // AI bo, then fleet
    CHECK(history(m) == "3 1 4");
    CHECK(m.remove_dashboard(1));
    CHECK(m.tab(m.active()).id == 1 && m.tab(m.active()).name == "bo" && history(m) == "3 1");
    // With no tab left in the history, the tab now at its place shows and is the history.
    Model n({}, Names{"sprint"});
    CHECK(n.add_ai({"ada", ""}));
    CHECK(n.remove_dashboard(0));
    CHECK(ids(n) == "1" && n.active() == 0 && history(n) == "1");
    Model alone({}, Names{"sprint"});
    CHECK(alone.remove_dashboard(0));
    CHECK(alone.tab_count() == 0 && alone.active() == 0 && history(alone).empty());
}

void remove_dashboard_refuses_every_other_tab() {
    Model m(three(), Names{"sprint"});
    CHECK(m.add_terminal() == 4);
    const Model before = m;
    CHECK(!m.remove_dashboard(1));     // an AI's
    CHECK(!m.remove_dashboard(4));     // a terminal's
    CHECK(!m.remove_dashboard(5));
    CHECK(!m.remove_dashboard(kHuge));
    CHECK(!m.remove_ai(0));            // and remove_ai refuses a dashboard's
    CHECK(same(m, before));
}

// The strip follows the server's dashboard list: a name gone loses its tab, a new name gets one at the dashboards'
// end, in the list's order; the tabs that stay keep the person's order; a rename is a remove and an add.
void sync_dashboards_follows_the_list() {
    Model m(three(), Names{"sprint"});
    m.add_terminal();                        // id 4, active
    auto c = m.sync_dashboards({"fleet", "sprint", "CI runs"});
    CHECK(names(m) == "sprint fleet CI runs ada bo cy " && c.removed.empty());
    CHECK((c.added == Names{"fleet", "CI runs"}));
    CHECK(m.tab(m.active()).kind == TabKind::Terminal);   // the active tab stays active
    c = m.sync_dashboards({"fleet", "sprint", "CI runs"});  // the same list again changes nothing
    CHECK(c.empty() && names(m) == "sprint fleet CI runs ada bo cy ");
    CHECK(m.move_tab(2, 0));                 // the person's order: CI runs first
    c = m.sync_dashboards({"sprint", "fleet", "CI runs", "notes"});
    CHECK(names(m) == "CI runs sprint fleet notes ada bo cy " && (c.added == Names{"notes"}) && c.removed.empty());
    const std::size_t fleetId = m.tab(2).id;
    CHECK(m.select_tab(2));                  // fleet active
    c = m.sync_dashboards({"notes", "sprint", "fleet board", "CI runs"});   // fleet renamed
    CHECK((c.removed == Names{"fleet"}) && (c.added == Names{"fleet board"}));
    CHECK(names(m) == "CI runs sprint notes fleet board ada bo cy " && m.tab(3).id != fleetId);
    CHECK(m.tab(m.active()).kind == TabKind::Terminal);   // fleet was active: the tab selected before it shows
    c = m.sync_dashboards({"notes", "notes", ""});        // a repeated or empty name makes one tab, or none
    CHECK((c.removed == Names{"CI runs", "sprint", "fleet board"}) && c.added.empty());
    CHECK(names(m) == "notes ada bo cy ");
    c = m.sync_dashboards({});                             // none: no dashboard tab
    CHECK((c.removed == Names{"notes"}) && names(m) == "ada bo cy ");
}

// A tab group a fork names the "dashboard" type for holds the dashboards (window.star's dashboards group).
void dashboards_go_to_the_group_that_names_their_type() {
    Model m({{"ada", ""}}, Names{"sprint"});
    m.set_tab_groups({{"boards", {"dashboard"}}, {"people", {"ai"}}, {"shells", {"terminal"}, true}});
    CHECK(m.tab(0).group == "boards" && m.tab(1).group == "people");
    CHECK(m.add_dashboard("fleet"));
    CHECK(m.tab(1).name == "fleet" && m.tab(1).group == "boards" && m.tab(2).name == "ada");
}

// ---- AIs from the server's list (Window.tla AddAI, RemoveAI) ----

// An AI's tab goes at the end of the AIs' zone, before every terminal, with a new id, holding nothing; the
// active tab stays active and the history is untouched.
void add_ai_goes_to_the_end_of_the_ais() {
    Model m({{"ada", "m1"}}, {"sprint"});
    CHECK(m.add_terminal() == 2);
    CHECK(history(m) == "1 2" && m.active() == 2);
    CHECK(m.add_ai({"bo", ""}));
    CHECK(ids(m) == "1 0 3 2");
    CHECK(m.tab(2).name == "bo" && m.tab(2).kind == TabKind::AI && m.tab(2).transcript.empty());
    CHECK(m.tab(2).draft.empty() && m.tab(2).queue.empty());
    CHECK(m.active() == 3 && m.tab(3).id == 2);   // the terminal, shifted right
    CHECK(history(m) == "1 2");
    CHECK(m.add_terminal() == 4);   // the ids go on after the AI's
}

// The first tab in an empty strip is active, and the history.
void add_ai_to_an_empty_strip_selects_it() {
    Model m({});
    CHECK(m.add_ai({"ada", ""}));
    CHECK(m.tab_count() == 1 && m.active() == 0 && m.tab(0).id == 0 && history(m) == "0");
    CHECK(m.add_ai({"bo", ""}));
    CHECK(ids(m) == "0 1" && m.active() == 0 && history(m) == "0");
}

void add_ai_refuses_an_empty_or_standing_name() {
    Model m(three());
    const Model before = m;
    CHECK(!m.add_ai({"", "m"}));
    CHECK(!m.add_ai({"bo", "other"}));
    CHECK(same(m, before));
}

// Removing an AI's tab takes its transcript, draft and queue with it; the tabs after it shift left.
void remove_ai_removes_exactly_that_tab() {
    Model m(three(), {"sprint"});
    CHECK(m.append(2, Entry{EntryKind::AI, "said"}));
    CHECK(m.set_draft(2, "unsent"));
    CHECK(m.remove_ai(2));
    CHECK(ids(m) == "3 0 2" && names(m) == "sprint ada cy" && m.active() == 0);
    CHECK(history(m) == "3");
    CHECK(m.add_ai({"bo", ""}));   // back: a new tab, empty, with a new id
    CHECK(ids(m) == "3 0 2 4" && m.tab(3).transcript.empty() && m.tab(3).draft.empty());
}

// An active AI's tab removed: the tab selected before it shows, by close's rule.
void remove_active_ai_goes_back_to_the_tab_selected_before() {
    Model m(three(), {"sprint"});
    CHECK(m.select_tab(3) && m.select_tab(2));
    CHECK(history(m) == "3 2 1");
    CHECK(m.remove_ai(2));
    CHECK(m.tab(m.active()).id == 2 && history(m) == "3 2");
}

// With no tab left in the history, the tab now at its place shows and is the history: an AI's tab that arrived
// while a terminal was active, and was never selected, once the terminal closes (the counterexample TLC found in
// MCWindowAIsEmpty.cfg before Window.tla's ClosedHistory).
void close_with_an_empty_history_enters_the_tab_that_shows() {
    Model m({});
    CHECK(m.add_terminal() == 0);
    CHECK(m.add_ai({"ada", ""}));
    CHECK(ids(m) == "1 0" && m.active() == 1 && history(m) == "0");
    CHECK(m.close_tab(1));
    CHECK(ids(m) == "1" && m.active() == 0 && history(m) == "1");
    CHECK(m.tab(m.active()).id == m.selection_history().back());
    Model n({});
    CHECK(n.add_ai({"ada", ""}) && n.add_ai({"bo", ""}));
    CHECK(n.remove_ai(0));
    CHECK(ids(n) == "1" && n.active() == 0 && history(n) == "1");
    CHECK(n.remove_ai(0));
    CHECK(n.tab_count() == 0 && n.active() == 0 && history(n).empty());
}

void remove_ai_refuses_every_other_tab() {
    Model m(three(), {"sprint"});
    CHECK(m.add_terminal() == 4);
    const Model before = m;
    CHECK(!m.remove_ai(0));   // a dashboard's
    CHECK(!m.remove_ai(4));   // a terminal
    CHECK(!m.remove_ai(5));
    CHECK(!m.remove_ai(kHuge));
    CHECK(same(m, before));
}

// The busy cursor's breathe, with time as an argument: dimmest at the start of each breath, brightest halfway, once
// every kBreathSeconds, rising then falling; a time before 0 counts as 0.
void cursor_breathes_once_a_breath() {
    using nexus::breathLevel;
    using nexus::kBreathLevels;
    using nexus::kBreathSeconds;
    CHECK(breathLevel(0) == 0);
    CHECK(breathLevel(-5) == 0);
    CHECK(breathLevel(kBreathSeconds / 2) == kBreathLevels - 1);
    for (double t0 : {0.0, 1000.0, 1000.25}) {
        for (int i = 0; i < 100; ++i) {
            const double t = t0 + kBreathSeconds * i / 100;
            CHECK(breathLevel(t) == breathLevel(t + kBreathSeconds));     // periodic
            const int level = breathLevel(t);
            CHECK(level >= 0 && level < kBreathLevels);
        }
    }
    int last = breathLevel(0);
    for (int i = 1; i <= 50; ++i) {          // rises through the first half
        const int level = breathLevel(kBreathSeconds * i / 100);
        CHECK(level >= last);
        last = level;
    }
    for (int i = 51; i <= 100; ++i) {        // and falls through the second
        const int level = breathLevel(kBreathSeconds * i / 100);
        CHECK(level <= last);
        last = level;
    }
}

// The cursor's colours: the busy one breathes in lightness only, brighter than the steady idle blue at every level;
// red is red; the lost grey has no chroma and is dimmer than every blue, so it never reads as one.
void cursor_colours() {
    using nexus::CursorState;
    using nexus::cursorColor;
    using nexus::kBreathLevels;
    const nexus::Oklch dim = cursorColor(CursorState::Busy, 0);
    const nexus::Oklch bright = cursorColor(CursorState::Busy, kBreathLevels - 1);
    CHECK(bright.l > dim.l && bright.c == dim.c && bright.h == dim.h);
    const nexus::Oklch idle = cursorColor(CursorState::Idle, 0);
    CHECK(idle.l == cursorColor(CursorState::Idle, kBreathLevels - 1).l);   // steady
    CHECK(dim.l > idle.l && idle.h > 200 && idle.h < 280 && dim.h > 200 && dim.h < 280);
    const nexus::Oklch down = cursorColor(CursorState::Down, 7);
    CHECK(down.c > 0.1f && (down.h < 45 || down.h > 345));
    const nexus::Oklch lost = cursorColor(CursorState::Lost, 7);
    CHECK(lost.c == 0 && lost.l < idle.l && lost.l < dim.l);
}

// Each state's look (cursor.h cursorLook; models/GreyCursor.tla LookOf): the solid grey cell is Idle's alone, so grey
// always means stopped and waiting for input; Lost is the hollow outline, never grey and never the pulse; working
// pulses; down is red.
void cursor_looks() {
    using nexus::CursorLook;
    using nexus::CursorState;
    using nexus::cursorLook;
    CHECK(cursorLook(CursorState::Idle) == CursorLook::Grey);
    CHECK(cursorLook(CursorState::Lost) == CursorLook::Outline);
    CHECK(cursorLook(CursorState::Busy) == CursorLook::Pulse && cursorLook(CursorState::Working) == CursorLook::Pulse);
    CHECK(cursorLook(CursorState::Down) == CursorLook::Red);
    CHECK(cursorLook(CursorState::None) == CursorLook::None);
    for (const auto s : {CursorState::None, CursorState::Busy, CursorState::Working, CursorState::Down, CursorState::Lost})
        CHECK(cursorLook(s) != CursorLook::Grey);
    static_assert(nexus::kLostOutlinePoints == 1.5f);
}

void fork_restore_accepts_only_reachable_groups() {
    std::vector<nexus::TabGroup> groups{{"A", {"ai"}, false, {"B"}}, {"B", {"left"}, false, {"A"}},
                                        {"C", {"right"}, false, {"B"}}};
    Model m({{"first", ""}});
    m.set_tab_groups(groups);
    const auto b = m.open_extension("left", "B", "Left");
    const auto c = m.open_extension("right", "C", "Right");
    m.select_tab(0);
    CHECK(!m.move_to_group(0, "C", 1));  // interactive moves require a direct edge
    CHECK(m.move_to_group(0, "B", 0));
    CHECK(m.move_to_group(0, "C", 1));
    CHECK(m.tab(m.active()).id == 0 && m.tab(m.active()).group == "C");
    Model restored({{"first", ""}});
    restored.set_tab_groups(groups);
    restored.open_extension("left", "B", "Left");
    restored.open_extension("right", "C", "Right");
    restored.restore_tab_layout({{b, "B"}, {c, "C"}, {0, "C"}});
    CHECK(restored.tab(2).id == 0 && restored.tab(2).group == "C");
    groups[2].acceptsFrom.clear();
    restored.set_tab_groups(groups);
    CHECK(restored.tab(0).id == 0 && restored.tab(0).group == "A");
    CHECK(restored.tab(restored.active()).id == c);
    restored.restore_tab_layout({{b, "B"}, {c, "C"}, {0, "C"}});
    CHECK(restored.tab(0).id == 0 && restored.tab(0).group == "A");
}

struct Case {
    const char* name;
    void (*fn)();
};

const Case kCases[] = {
    {"fork_restore_accepts_only_reachable_groups", fork_restore_accepts_only_reachable_groups},
    {"construct_one_tab_per_ai_in_order", construct_one_tab_per_ai_in_order},
    {"empty_ai_list_refuses_everything", empty_ai_list_refuses_everything},
    {"select_in_range_changes_only_active", select_in_range_changes_only_active},
    {"select_out_of_range_changes_nothing", select_out_of_range_changes_nothing},
    {"set_draft_changes_only_that_draft", set_draft_changes_only_that_draft},
    {"set_draft_out_of_range_changes_nothing", set_draft_out_of_range_changes_nothing},
    {"send_appends_person_and_clears_that_draft", send_appends_person_and_clears_that_draft},
    {"queue_appends_to_that_tabs_queue_not_the_transcript", queue_appends_to_that_tabs_queue_not_the_transcript},
    {"take_queued_takes_the_oldest_only", take_queued_takes_the_oldest_only},
    {"take_queued_refusals_change_nothing", take_queued_refusals_change_nothing},
    {"only_queue_touches_a_queue", only_queue_touches_a_queue},
    {"send_keeps_surrounding_whitespace", send_keeps_surrounding_whitespace},
    {"whitespace_drafts_are_refused", whitespace_drafts_are_refused},
    {"non_ascii_whitespace_is_text", non_ascii_whitespace_is_text},
    {"send_out_of_range_changes_nothing", send_out_of_range_changes_nothing},
    {"append_adds_that_entry_to_that_tab", append_adds_that_entry_to_that_tab},
    {"append_out_of_range_changes_nothing", append_out_of_range_changes_nothing},
    {"transcripts_only_grow", transcripts_only_grow},
    {"large_transcript_keeps_order", large_transcript_keeps_order},
    {"large_draft_round_trips", large_draft_round_trips},
    {"construct_gives_each_tab_its_ais_id", construct_gives_each_tab_its_ais_id},
    {"move_first_to_last_and_last_to_first", move_first_to_last_and_last_to_first},
    {"move_shifts_the_tabs_between", move_shifts_the_tabs_between},
    {"move_adjacent_swaps", move_adjacent_swaps},
    {"move_to_itself_is_true_and_changes_nothing", move_to_itself_is_true_and_changes_nothing},
    {"move_carries_everything_the_tab_holds", move_carries_everything_the_tab_holds},
    {"move_keeps_the_active_ai", move_keeps_the_active_ai},
    {"repeated_moves_are_a_permutation", repeated_moves_are_a_permutation},
    {"move_out_of_range_changes_nothing", move_out_of_range_changes_nothing},
    {"move_with_one_tab_or_none", move_with_one_tab_or_none},
    {"add_terminal_appends_selects_and_returns_a_new_id", add_terminal_appends_selects_and_returns_a_new_id},
    {"ids_are_never_reused", ids_are_never_reused},
    {"close_refuses_a_ai_and_out_of_range", close_refuses_a_ai_and_out_of_range},
    {"close_removes_exactly_that_tab", close_removes_exactly_that_tab},
    {"close_active_goes_back_to_the_tab_selected_before", close_active_goes_back_to_the_tab_selected_before},
    {"close_goes_back_across_kinds", close_goes_back_across_kinds},
    {"close_skips_closed_tabs", close_skips_closed_tabs},
    {"history_follows_selection_only", history_follows_selection_only},
    {"a_terminal_takes_no_text", a_terminal_takes_no_text},
    {"moves_stay_in_their_zone", moves_stay_in_their_zone},
    {"dashboards_stand_first_in_order_with_the_ais_after", dashboards_stand_first_in_order_with_the_ais_after},
    {"constructor_skips_empty_and_repeated_dashboard_names", constructor_skips_empty_and_repeated_dashboard_names},
    {"dashboard_takes_no_text", dashboard_takes_no_text},
    {"dashboards_move_only_among_themselves", dashboards_move_only_among_themselves},
    {"dashboard_never_closes", dashboard_never_closes},
    {"dashboard_alone_without_ais", dashboard_alone_without_ais},
    {"add_dashboard_goes_to_the_end_of_the_dashboards", add_dashboard_goes_to_the_end_of_the_dashboards},
    {"add_dashboard_to_an_empty_strip_selects_it", add_dashboard_to_an_empty_strip_selects_it},
    {"add_dashboard_refuses_an_empty_or_standing_name", add_dashboard_refuses_an_empty_or_standing_name},
    {"remove_dashboard_removes_exactly_that_tab", remove_dashboard_removes_exactly_that_tab},
    {"remove_active_dashboard_goes_back_to_the_tab_selected_before",
        remove_active_dashboard_goes_back_to_the_tab_selected_before},
    {"remove_dashboard_refuses_every_other_tab", remove_dashboard_refuses_every_other_tab},
    {"sync_dashboards_follows_the_list", sync_dashboards_follows_the_list},
    {"dashboards_go_to_the_group_that_names_their_type", dashboards_go_to_the_group_that_names_their_type},
    {"add_ai_goes_to_the_end_of_the_ais", add_ai_goes_to_the_end_of_the_ais},
    {"add_ai_to_an_empty_strip_selects_it", add_ai_to_an_empty_strip_selects_it},
    {"add_ai_refuses_an_empty_or_standing_name", add_ai_refuses_an_empty_or_standing_name},
    {"remove_ai_removes_exactly_that_tab", remove_ai_removes_exactly_that_tab},
    {"remove_active_ai_goes_back_to_the_tab_selected_before",
        remove_active_ai_goes_back_to_the_tab_selected_before},
    {"close_with_an_empty_history_enters_the_tab_that_shows", close_with_an_empty_history_enters_the_tab_that_shows},
    {"remove_ai_refuses_every_other_tab", remove_ai_refuses_every_other_tab},
    {"cursor_breathes_once_a_breath", cursor_breathes_once_a_breath},
    {"cursor_colours", cursor_colours},
    {"cursor_looks", cursor_looks},
};

} // namespace

int main(int argc, char** argv) {
    if (argc > 2) {
        std::fprintf(stderr, "usage: model_test [case]\n");
        return 2;
    }
    if (argc == 2 && std::strcmp(argv[1], "--list") == 0) {
        for (const Case& c : kCases)
            std::printf("%s\n", c.name);
        return 0;
    }
    std::size_t ran = 0;
    for (const Case& c : kCases) {
        if (argc == 2 && std::strcmp(argv[1], c.name) != 0)
            continue;
        const int before = failures;
        c.fn();
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", c.name);
        ++ran;
    }
    if (ran == 0) {
        std::fprintf(stderr, "model_test: no case named %s (--list lists them)\n", argc == 2 ? argv[1] : "");
        return 2;
    }
    return failures == 0 ? 0 : 1;
}
