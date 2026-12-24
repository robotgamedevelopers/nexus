// The server's terminals (app/terminals), logic only: no process, no Prax, no clock. v1.0.80's
// tests/server/terminals_test.cpp, its cases carried where the code is, and the link's own.
//
//   book    every action and every refusal, the epoch in each id, the owner's gate
//   modes   set and reset, split sequences, strings skipped, the resets
//   paint   what the window writes into its own emulator, and what it never writes
//   fate    what a tab makes of what the window holds, and the modes' text
//   link    over a real link in memory: a state carries only what changed, each action is done once across lost links
//           and a server's restart, the owner's gate, refusals reach the window, hostile frames
#include "terminal_book.h"
#include "terminal_link.h"
#include "terminal_modes.h"
#include "terminal_view.h"

#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::terminals;
namespace sync_ns = nexus::app::sync;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

TerminalAction create(std::string opener = "w1", std::uint32_t columns = 100, std::uint32_t rows = 30) {
    TerminalAction a;
    a.kind = ActionKind::Create;
    a.opener = std::move(opener);
    a.columns = columns;
    a.rows = rows;
    return a;
}

TerminalAction on(ActionKind kind, TerminalId id, std::string input = {}) {
    TerminalAction a;
    a.kind = kind;
    a.terminal = id;
    a.input.assign(input.begin(), input.end());
    return a;
}

TerminalOutcome apply(TerminalBook& book, TerminalAction a, bool owner, std::uint64_t now_ms = 0) {
    return book.apply(a, owner, now_ms);
}

void test_book() {
    TerminalBook book(7);
    // Only the owner's link gets a shell.
    auto o = apply(book, create(), false);
    CHECK(o.refused == kNotOwner);
    CHECK(o.effect.kind == TerminalEffect::Kind::None);
    CHECK(book.terminals().empty());

    o = apply(book, create("w1", 100, 30), true);
    CHECK(o.refused.empty());
    CHECK(o.effect.kind == TerminalEffect::Kind::Spawn);
    const TerminalId id = o.effect.id;
    CHECK((id >> 32) == 7);         // the epoch is in the id
    CHECK((id & 0xffffffffu) == 1);
    CHECK(o.effect.columns == 100 && o.effect.rows == 30);
    CHECK(book.find(id) && o.effect.opener == "w1" && book.find(id)->state == TerminalBook::State::Running);

    // A create that names no screen gets 80 by 24; one past the bounds is held to them.
    auto d = apply(book, create("w2", 0, 0), true);
    CHECK(d.effect.columns == kDefaultTerminalColumns && d.effect.rows == kDefaultTerminalRows);
    auto big = apply(book, create("w3", 100000, 100000), true);
    CHECK(big.effect.columns == kMaxTerminalColumns && big.effect.rows == kMaxTerminalRows);

    // Input to a running terminal is written; empty input does nothing; too much is refused whole.
    o = apply(book, on(ActionKind::Input, id, "ls\r"), true);
    CHECK(o.refused.empty() && o.effect.kind == TerminalEffect::Kind::Write && o.effect.id == id);
    o = apply(book, on(ActionKind::Input, id, ""), true);
    CHECK(o.refused.empty() && o.effect.kind == TerminalEffect::Kind::None);
    o = apply(book, on(ActionKind::Input, id, std::string(kMaxTerminalInput + 1, 'x')), true);
    CHECK(!o.refused.empty() && o.effect.kind == TerminalEffect::Kind::None);
    o = apply(book, on(ActionKind::Input, 12345, "hunter2"), true);
    CHECK(o.refused == kRestarted);

    // Resize, bounded.
    TerminalAction r = on(ActionKind::Resize, id);
    r.columns = 120;
    r.rows = 0;     // 0 keeps what it was
    o = apply(book, r, true);
    CHECK(o.effect.kind == TerminalEffect::Kind::Resize && o.effect.columns == 120 && o.effect.rows == 30);

    // Its shell ends: shown, never silent; input is refused; a resize still taken; the end reported once.
    book.ended(id, ended_code(false, 3));
    CHECK(book.find(id)->state == TerminalBook::State::Ended && book.find(id)->ended == "exit 3");
    book.ended(id, ended_code(true, 9));
    CHECK(book.find(id)->ended == "exit 3");
    o = apply(book, on(ActionKind::Input, id, "x"), true);
    CHECK(o.refused == kShellEnded && o.effect.kind == TerminalEffect::Kind::None);
    CHECK(ended_code(true, 9) == "signal 9");
    book.ended(d.effect.id, "");
    CHECK(book.find(d.effect.id)->ended == "exit 0");

    // Close: an ended one and a running one are removed; a second close is refused.
    o = apply(book, on(ActionKind::Close, id), true);
    CHECK(o.refused.empty() && o.effect.kind == TerminalEffect::Kind::Close && !book.find(id));
    o = apply(book, on(ActionKind::Close, big.effect.id), true);
    CHECK(o.refused.empty() && o.effect.kind == TerminalEffect::Kind::Close && !book.find(big.effect.id));
    o = apply(book, on(ActionKind::Close, big.effect.id), true);
    CHECK(o.refused == kNoTerminal);
    // A closed terminal never receives input.
    o = apply(book, on(ActionKind::Input, big.effect.id, "x"), true);
    CHECK(!o.refused.empty() && o.effect.kind == TerminalEffect::Kind::None);

    // An id of another run (another epoch) is never this run's: its input is refused, saying the server restarted.
    TerminalBook next(8);
    o = apply(next, on(ActionKind::Input, id, "x"), true);
    CHECK(o.refused == kRestarted && o.effect.kind == TerminalEffect::Kind::None);
    auto fresh = apply(next, create(), true);
    CHECK(fresh.effect.id != id && (fresh.effect.id >> 32) == 8);

    // No count bound (v2 adds none): past v1's sixteen, each create still makes a terminal of its own.
    TerminalBook many(9);
    for (std::uint32_t k = 1; k <= 40; ++k) {
        o = apply(many, create(), true);
        CHECK(o.refused.empty() && (o.effect.id & 0xffffffffu) == k);
    }
    CHECK(many.terminals().size() == 40);
    bool threw = false;
    try {
        TerminalBook zero(0);
    } catch (const std::logic_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(new_epoch() != 0);
}

void test_modes() {
    TerminalModes m;
    m.feed("\x1b[?1h\x1b[?2004h");
    CHECK(m.text() == "1,2004");
    m.feed("\x1b[?1l");
    CHECK(m.text() == "2004");
    // Split across reads.
    m.feed("\x1b[?10");
    m.feed("00;1006h");
    CHECK(m.text() == "1000,1006,2004");
    // A mode that is not an input mode is not kept (the alternate screen).
    m.feed("\x1b[?1049h\x1b[?25l");
    CHECK(m.text() == "1000,1006,2004");
    // The keypad.
    m.feed("\x1b=");
    CHECK(m.text() == "66,1000,1006,2004");
    m.feed("\x1b>");
    CHECK(m.text() == "1000,1006,2004");
    // A string's bytes never read as a mode, whether it ends with BEL or ST.
    m.feed("\x1b]0;\x1b[?1h title\x07");
    m.feed("\x1bP\x1b[?66h\x1b\\");
    CHECK(m.text() == "1000,1006,2004");
    // CAN cancels a sequence.
    m.feed("\x1b[?1\x18h");
    CHECK(m.text() == "1000,1006,2004");
    // DECSTR and RIS reset all.
    m.feed("\x1b[!p");
    CHECK(m.text().empty());
    m.feed("\x1b[?1;2004h");
    CHECK(m.text() == "1,2004");
    m.feed("\x1b" "c");
    CHECK(m.text().empty());
    // An intermediate byte makes it another sequence; a parameter run past the bound is dropped.
    m.feed("\x1b[?1$h");
    CHECK(m.text().empty());
    m.feed("\x1b[?" + std::string(200, '1') + "h");
    CHECK(m.text().empty());
}

TerminalAction closing(TerminalId id, std::uint32_t seconds, std::uint32_t most) {
    TerminalAction a = on(ActionKind::Close, id);
    a.keep_seconds = seconds;
    a.keep_most = most;
    return a;
}

// Undo close: v1.0.80's tests/window/test_terminal_undo.cpp, its list's cases.
void test_undo() {
    TerminalBook book(7);
    std::vector<TerminalId> id;
    for (int i = 0; i < 5; ++i) id.push_back(apply(book, create(), true).effect.id);
    const auto reopen = [&](std::uint64_t now) {
        TerminalAction a = create("again");
        a.kind = ActionKind::Reopen;
        return apply(book, a, true, now);
    };
    CHECK(reopen(0).refused == kNoneKept);
    // Kept: no effect on the shell, and no longer there to be typed into or closed again.
    auto o = apply(book, closing(id[0], 600, 2), true, 1000);
    CHECK(o.refused.empty() && o.effect.kind == TerminalEffect::Kind::None && o.ends.empty() && book.find(id[0])->kept);
    CHECK(apply(book, on(ActionKind::Input, id[0], "x"), true).refused == kNoTerminal);
    CHECK(apply(book, on(ActionKind::Close, id[0]), true).refused == kNoTerminal);
    // The newest comes back first, with the name it is reopened by.
    CHECK(apply(book, closing(id[1], 600, 2), true, 2000).ends.empty());
    CHECK(reopen(3000).refused.empty() && !book.find(id[1])->kept && book.find(id[1])->reopened_as == "again");
    CHECK(apply(book, on(ActionKind::Input, id[1], "x"), true).effect.kind == TerminalEffect::Kind::Write);
    // Past the most kept, the oldest ends.
    CHECK(apply(book, closing(id[1], 600, 2), true, 4000).ends.empty());
    o = apply(book, closing(id[2], 600, 2), true, 5000);
    CHECK(o.ends == std::vector<TerminalId>{id[0]} && book.find(id[0]) == nullptr);
    // Its time: not before, and at it.
    CHECK(book.expire(603999).empty());
    CHECK(book.expire(604000) == std::vector<TerminalId>{id[1]} && book.find(id[1]) == nullptr);
    // One whose time passed is not brought back by a reopen that comes first.
    o = reopen(700000);
    CHECK(o.refused == kNoneKept && o.ends == std::vector<TerminalId>{id[2]});
    // A kept shell that ends goes; 0 seconds, 0 kept, or an ended shell ends at once.
    CHECK(apply(book, closing(id[3], 600, 16), true, 0).ends.empty());
    CHECK(book.ended(id[3], "exit 0") && book.find(id[3]) == nullptr);
    CHECK(!book.ended(id[4], "exit 0") && book.find(id[4]) != nullptr);
    CHECK(apply(book, closing(id[4], 600, 16), true, 0).effect.kind == TerminalEffect::Kind::Close);
    const TerminalId a = apply(book, create(), true).effect.id, b = apply(book, create(), true).effect.id;
    CHECK(apply(book, closing(a, 0, 16), true, 0).effect.kind == TerminalEffect::Kind::Close);
    CHECK(apply(book, closing(b, 600, 0), true, 0).effect.kind == TerminalEffect::Kind::Close);
    CHECK(book.terminals().empty());
}

TerminalRef view(TerminalId id, std::vector<std::string> rows, std::string ended = {}) {
    auto v = std::make_shared<TerminalView>();
    v->id = id;
    v->opener = "w1";
    v->title = "zsh";
    v->columns = 20;
    v->rows = static_cast<std::uint32_t>(rows.size());
    v->cursor_column = 2;
    v->cursor_row = 1;
    v->modes = "1";
    v->ended = std::move(ended);
    for (auto& r : rows) v->lines.push_back(std::make_shared<const std::string>(std::move(r)));
    return v;
}

void test_paint() {
    const TerminalRef a = view(1, {"one", "two", "three"});
    // First paint: autowrap off, erased, every row, the modes, the cursor.
    std::string p = paint_terminal(nullptr, *a, 20, 3);
    CHECK(p.rfind("\x1b[?1049l\x1b[?7l", 0) == 0);
    CHECK(contains(p, "\x1b[2J") && contains(p, "one") && contains(p, "two") && contains(p, "three"));
    CHECK(contains(p, "\x1b[?1h") && contains(p, "\x1b[?2004l"));
    CHECK(contains(p, "\x1b[2;3H\x1b[?25h"));
    // Only the rows that changed, and only the modes that changed.
    auto b = std::make_shared<TerminalView>(*a);
    b->lines[1] = std::make_shared<const std::string>("TWO");
    b->modes = "1,2004";
    p = paint_terminal(a.get(), *b, 20, 3);
    CHECK(contains(p, "TWO") && !contains(p, "one") && !contains(p, "three") && !contains(p, "\x1b[2J"));
    CHECK(contains(p, "\x1b[?2004h") && !contains(p, "\x1b[?1h"));
    // Rows past the window's screen are left out; the cursor is kept on it.
    p = paint_terminal(nullptr, *a, 20, 2);
    CHECK(!contains(p, "three") && contains(p, "\x1b[2;3H"));
    p = paint_terminal(nullptr, *a, 1, 1);
    CHECK(contains(p, "\x1b[1;1H"));
    // A row that is not as paintRow writes it is never written.
    auto c = std::make_shared<TerminalView>(*a);
    c->lines[0] = std::make_shared<const std::string>("evil\x1b]52;c;Zm9v\x07");
    p = paint_terminal(nullptr, *c, 20, 3);
    CHECK(!contains(p, "evil") && !contains(p, "]52"));
    CHECK(!clean_row("a\nb") && !clean_row("\x1b[?1h") && !clean_row("\xc2\x9b" "1m"));
    CHECK(!clean_row("\x1b[1") && !clean_row("\x1b") && clean_row("\x1b[0;38:2:1:2:3mx"));
    // An ended terminal hides its cursor.
    auto e = std::make_shared<TerminalView>(*a);
    e->ended = "exit 0";
    CHECK(contains(paint_terminal(nullptr, *e, 20, 3), "\x1b[?25l"));
}

HistoryRef lines_of(int first, int end) {
    auto out = std::make_shared<std::vector<LineRef>>();
    for (int i = first; i < end; ++i) out->push_back(std::make_shared<const std::string>("old-" + std::to_string(i)));
    return out;
}

// `v` with `more` lines after its history, and `gone` fewer at its start; what stays is the same lines.
std::shared_ptr<TerminalView> scrolled(const TerminalView& v, int gone, int more) {
    auto out = std::make_shared<TerminalView>(v);
    auto lines = std::make_shared<std::vector<LineRef>>(v.history->begin() + gone, v.history->end());
    const auto added = lines_of(int(v.history_end()), int(v.history_end()) + more);
    lines->insert(lines->end(), added->begin(), added->end());
    out->history_first += std::uint64_t(gone);
    out->history = lines;
    return out;
}

void test_history() {
    auto a = std::make_shared<TerminalView>(*view(1, {"one", "two", "three"}));
    a->history = lines_of(0, 5);
    // The first paint writes every line on the top row and scrolls it off, in order, then the screen.
    std::string p = paint_terminal(nullptr, *a, 20, 3);
    CHECK(p.find("old-0") < p.find("old-4") && p.find("old-4") < p.find("one") && contains(p, "\x1b[3J"));
    CHECK(contains(p, "\x1b[H\x1b[2Kold-0\x1b[0m\x1b[3;1H\n"));
    // A line more: that line alone, and every row, since each moved.
    auto b = scrolled(*a, 0, 1);
    CHECK(common_history(*a, *b) == 5);
    p = paint_terminal(a.get(), *b, 20, 3);
    CHECK(contains(p, "old-5") && !contains(p, "old-4") && !contains(p, "\x1b[2J") && contains(p, "three"));
    // Lines taken back, cleared or wrapped anew, or another screen: painted afresh.
    p = paint_terminal(b.get(), *a, 20, 3);
    CHECK(contains(p, "\x1b[3J") && contains(p, "old-0") && !contains(p, "old-5"));
    auto cleared = std::make_shared<TerminalView>(*a);
    cleared->history_first = 5;
    cleared->history = nullptr;
    p = paint_terminal(a.get(), *cleared, 20, 3);
    CHECK(contains(p, "\x1b[3J") && !contains(p, "old-"));
    auto anew = std::make_shared<TerminalView>(*a);
    anew->history = lines_of(0, 5);     // the same words, other lines
    CHECK(common_history(*a, *anew) == 0);
    CHECK(contains(paint_terminal(a.get(), *anew, 20, 3), "\x1b[3J"));
    auto alt = std::make_shared<TerminalView>(*a);
    alt->alternate = true;
    p = paint_terminal(nullptr, *alt, 20, 3);
    CHECK(p.find("old-4") < p.find("\x1b[?1049h") && p.find("\x1b[?1049h") < p.find("one"));
    // The screen changed and nothing else: the scrollback stays, and every row is the other screen's.
    p = paint_terminal(a.get(), *alt, 20, 3);
    CHECK(!contains(p, "old-") && !contains(p, "\x1b[3J") && p.find("\x1b[?1049h") < p.find("one") && contains(p, "three"));
    CHECK(!contains(paint_terminal(alt.get(), *alt, 20, 3), "1049"));
    p = paint_terminal(alt.get(), *a, 20, 3);
    CHECK(!contains(p, "old-") && !contains(p, "\x1b[3J") && p.find("\x1b[?1049l") < p.find("one") && contains(p, "three"));
    // A line that left as the other screen came is written before it, and no more than that.
    auto both = std::make_shared<TerminalView>(*scrolled(*a, 0, 1));
    both->alternate = true;
    p = paint_terminal(a.get(), *both, 20, 3);
    CHECK(!contains(p, "\x1b[3J") && !contains(p, "old-0") && p.find("old-") < p.find("\x1b[?1049h"));
    // Lines that left while the other screen showed: afresh.
    CHECK(contains(paint_terminal(alt.get(), *scrolled(*a, 0, 1), 20, 3), "\x1b[3J"));
    // The oldest go past the most kept, as the window's emulator drops its own: only what came is written.
    auto full = std::make_shared<TerminalView>(*a);
    full->history = lines_of(0, int(kMaxTerminalHistory));
    auto next = scrolled(*full, 2, 2);
    CHECK(next->history_size() == kMaxTerminalHistory);
    p = paint_terminal(full.get(), *next, 20, 3);
    CHECK(!contains(p, "\x1b[3J") && contains(p, "old-10000") && contains(p, "old-10001") && !contains(p, "old-9999"));
    // A line that is not as the server paints it is never written.
    auto bad = std::make_shared<TerminalView>(*a);
    bad->history = std::make_shared<std::vector<LineRef>>(1, std::make_shared<const std::string>("evil\x1b]52;c;Zm9v\x07"));
    CHECK(!contains(paint_terminal(nullptr, *bad, 20, 3), "evil"));
}

void test_fate() {
    const TerminalId id = (TerminalId(5) << 32) | 1;
    const std::vector<TerminalRef> list{view(id, {"a"}), view(id + 1, {"b"}, "exit 0")};
    CHECK(terminal_fate(id, 5, 5, list) == TerminalFate::Running);
    CHECK(terminal_fate(id + 1, 5, 5, list) == TerminalFate::Ended);
    CHECK(terminal_fate(id + 2, 5, 5, list) == TerminalFate::Closed);
    CHECK(terminal_fate(id + 2, 4, 5, list) == TerminalFate::Restarted);
    std::vector<std::uint32_t> modes;
    CHECK(parse_modes("1,66,2004", modes) && modes.size() == 3);
    CHECK(parse_modes("", modes) && modes.empty());
    for (const char* bad : {"2004,1", "1049", "1,,2", "x"}) CHECK(!parse_modes(bad, modes));
    InputBytes secret{'h', 'u', 'n', 't', 'e', 'r', '2'};
    const std::uint8_t* at = secret.data();
    wipe(secret);
    CHECK(secret.empty() && at[0] == 0 && at[6] == 0);
}

// ---- The link ----

// Shells that remember what they were given.
struct Shells {
    std::vector<TerminalRef> views;
    std::vector<std::pair<TerminalId, std::string>> ended;
    std::string written;
    int spawned = 0, closed = 0;
    bool changed = false;
    void set(TerminalRef v) {
        for (TerminalRef& had : views) {
            if (had->id == v->id) {
                had = std::move(v);
                changed = true;
                return;
            }
        }
        views.push_back(std::move(v));
        changed = true;
    }
};

class FakeHost final : public TerminalHost {
public:
    explicit FakeHost(Shells& s) : s_(s) {}
    void post(TerminalEffect e) override {
        if (e.kind == TerminalEffect::Kind::Spawn) {
            ++s_.spawned;
            auto v = std::make_shared<TerminalView>(*view(e.id, {"one", "two", "three"}));
            v->opener = e.opener;
            s_.set(v);
        } else if (e.kind == TerminalEffect::Kind::Write) {
            s_.written.append(e.input.begin(), e.input.end());
        } else if (e.kind == TerminalEffect::Kind::Close) {
            ++s_.closed;    // its screen stays in the last report: the book's word is what counts
        }
    }
    bool pull(TerminalReport& out) override {
        if (!s_.changed) return false;
        s_.changed = false;
        out.views = s_.views;
        out.ended = std::move(s_.ended);
        s_.ended.clear();
        return true;
    }

private:
    Shells& s_;
};

struct Rig {
    Shells shells;
    std::uint64_t now_ms = 0;
    std::unique_ptr<TerminalCentre> centre;
    sync_ns::MemoryChannelPair pair;
    std::unique_ptr<TerminalServerLink> server;
    std::unique_ptr<TerminalWindowLink> window;
    bool owner = true;

    explicit Rig(bool owned = true) : owner(owned) {
        start(3);
        window = std::make_unique<TerminalWindowLink>(pair.window_side(), "w");
        pump();
    }
    void start(std::uint32_t epoch) {
        server.reset();
        shells = Shells{};
        centre = std::make_unique<TerminalCentre>(epoch, [this] { return std::make_unique<FakeHost>(shells); },
                                                  [this] { return now_ms; });
        server = std::make_unique<TerminalServerLink>(*centre, pair.server_side(), owner);
    }
    void drop() {
        pair.set_outage(true);
        pair.drop_channel_queues(kChannelTerminals);
    }
    void relink() {
        pair.set_outage(false);
        server = std::make_unique<TerminalServerLink>(*centre, pair.server_side(), owner);
        window->link_up();
    }
    void pump() {
        // Until neither says more: a long history goes a few frames at a time.
        std::uint64_t was = 0;
        for (int i = 0, still = 0; i < 4000 && still < 6; ++i) {
            window->tick();
            server->tick();
            still = window->taken() == was ? still + 1 : 0;
            was = window->taken();
        }
        window->tick();
    }
    TerminalId open(const char* opener = "tab-1") {
        window->create(opener, "/work", 100, 30);
        pump();
        for (const TerminalRef& v : window->terminals()) {
            if (v->opener == opener) return v->id;
        }
        return 0;
    }
};

void test_link() {
    {
        // A server's end says nothing to a window that has not spoken.
        Rig r;
        r.drop();
        r.pair.set_outage(false);
        TerminalServerLink fresh(*r.centre, r.pair.server_side(), true);
        for (int i = 0; i < 3; ++i) fresh.tick();
        std::uint8_t wire[256];
        std::size_t got = 1;
        CHECK(r.pair.window_side().receive(kChannelTerminals, wire, sizeof wire, got).is_ok() && got == 0);
    }
    {
        Rig r;
        CHECK(r.window->served() && r.window->current() && r.window->epoch() == 3 && r.window->terminals().empty());
        const TerminalId id = r.open();
        CHECK(id == ((TerminalId(3) << 32) | 1) && r.shells.spawned == 1);
        CHECK(*r.window->terminals()[0] == *r.shells.views[0]);
        CHECK(r.window->unanswered() == 0);

        // One row changes: the state carries it and not the others, and the window's others are the same strings.
        const auto held = r.window->terminals()[0];
        r.shells.set(view(id, {"one", "TWO-CHANGED", "three"}));
        r.server->tick();
        std::uint8_t wire[4096];
        std::size_t got = 0;
        CHECK(r.pair.window_side().receive(kChannelTerminals, wire, sizeof wire, got).is_ok() && got > 0);
        const std::string bytes(reinterpret_cast<const char*>(wire), got);
        CHECK(contains(bytes, "TWO-CHANGED") && !contains(bytes, "three"));
        r.pair.inject_server_to_window(kChannelTerminals, {wire, got});
        // A second change while that state is on its way waits for the window: one state at a time, the newest next.
        r.shells.set(view(id, {"one", "older", "three"}));
        r.server->tick();
        r.shells.set(view(id, {"one", "NEWEST", "three"}));
        r.server->tick();
        r.window->tick();
        CHECK(*r.window->terminals()[0]->lines[1] == "TWO-CHANGED");
        CHECK(r.window->terminals()[0]->lines[0] == held->lines[0]);
        r.pump();
        CHECK(*r.window->terminals()[0]->lines[1] == "NEWEST");

        // An action every tick holds no screen back: each tick answers the action and sends the screen it made.
        for (int i = 0; i < 20; ++i) {
            const std::string now = "typed-" + std::to_string(i);
            r.window->input(id, "k");
            r.window->tick();
            r.shells.set(view(id, {"one", now.c_str(), "three"}));
            r.server->tick();
            r.window->tick();
            CHECK(*r.window->terminals()[0]->lines[1] == now);
        }
        r.shells.written.clear();

        // The history: the window holds every line, a new line alone crosses the link, and the oldest go.
        auto tall = std::make_shared<TerminalView>(*r.window->terminals()[0]);
        tall->history = lines_of(0, 9000);
        r.shells.set(tall);
        r.pump();
        CHECK(*r.window->terminals()[0] == *tall);
        const auto taller = scrolled(*tall, 3, 2);
        r.shells.set(taller);
        r.server->tick();
        CHECK(r.pair.window_side().receive(kChannelTerminals, wire, sizeof wire, got).is_ok() && got > 0 && got < 1000);
        const std::string grown(reinterpret_cast<const char*>(wire), got);
        CHECK(contains(grown, "old-9001") && !contains(grown, "old-8999"));
        r.pair.inject_server_to_window(kChannelTerminals, {wire, got});
        const HistoryRef had = r.window->terminals()[0]->history;
        r.pump();
        CHECK(*r.window->terminals()[0] == *taller && (*r.window->terminals()[0]->history)[0] == (*had)[3]);
        // A row alone: the history stays the very same one.
        auto typed = std::make_shared<TerminalView>(*taller);
        typed->lines[0] = std::make_shared<const std::string>("typed");
        r.shells.set(typed);
        const HistoryRef still_had = r.window->terminals()[0]->history;
        r.pump();
        CHECK(*r.window->terminals()[0] == *typed && r.window->terminals()[0]->history == still_had);
        // Lines taken back, then others in their place; and all of them gone.
        auto back = std::make_shared<TerminalView>(*typed);
        auto fewer = std::make_shared<std::vector<LineRef>>(typed->history->begin(), typed->history->end() - 4);
        fewer->push_back(std::make_shared<const std::string>("another"));
        back->history = fewer;
        r.shells.set(back);
        r.pump();
        CHECK(*r.window->terminals()[0] == *back);
        auto none = std::make_shared<TerminalView>(*back);
        none->history_first = back->history_end();
        none->history = nullptr;
        r.shells.set(none);
        r.pump();
        CHECK(*r.window->terminals()[0] == *none);
        r.shells.set(view(id, {"one", "NEWEST", "three"}));
        r.pump();

        // Nothing changes: nothing is sent.
        const std::uint64_t still = r.window->revision();
        r.server->tick();
        CHECK(r.pair.window_side().receive(kChannelTerminals, wire, sizeof wire, got).is_ok() && got == 0);
        r.pump();
        CHECK(r.window->revision() == still);

        // A paste larger than an action goes as several, in order.
        std::string paste;
        for (int i = 0; paste.size() < 200000; ++i) paste += std::to_string(i) + "\n";
        r.window->input(id, paste);
        r.pump();
        CHECK(r.shells.written == paste && r.window->unanswered() == 0);

        // Its end, and its close.
        r.shells.set(view(id, {"one", "NEWEST", "three"}, "exit 0"));
        r.shells.ended.emplace_back(id, "exit 0");
        r.pump();
        CHECK(r.window->terminals()[0]->ended == "exit 0");
        r.window->input(id, "late");
        r.pump();
        auto refused = r.window->take_refusals();
        CHECK(refused.size() == 1 && refused[0].kind == ActionKind::Input && refused[0].terminal == id &&
              refused[0].why == kShellEnded);
        r.window->close(id);
        r.pump();
        CHECK(r.window->terminals().empty() && r.shells.closed == 1 && r.window->take_refusals().empty());
    }
    {
        // Actions done whose answers were lost with the link are not done again on the next.
        Rig r;
        const TerminalId id = r.open();
        r.window->input(id, "a");
        r.window->tick();
        r.server->tick();                   // done; the answer is on the link
        CHECK(r.shells.written == "a");
        r.drop();
        r.window->input(id, "b");           // typed with no link: it waits
        CHECK(r.window->unanswered() == 2);
        r.relink();
        r.pump();
        CHECK(r.shells.written == "ab" && r.window->unanswered() == 0 && r.window->take_refusals().empty());
        // And one the server never read is done, once.
        r.window->input(id, "c");
        r.window->tick();
        r.drop();
        r.relink();
        r.pump();
        CHECK(r.shells.written == "abc");
        // A refusal whose answer was lost comes on the next link.
        r.window->input(id + 9, "x");
        r.window->tick();
        r.server->tick();
        r.drop();
        r.relink();
        r.pump();
        const auto refused = r.window->take_refusals();
        CHECK(refused.size() == 1 && refused[0].why == kNoTerminal);
        CHECK(r.shells.spawned == 1 && r.window->terminals().size() == 1);
        // A new link the window was not told of: the server asks for its hello when it speaks.
        r.server = std::make_unique<TerminalServerLink>(*r.centre, r.pair.server_side(), true);
        r.window->input(id, "d");
        r.pump();
        CHECK(r.shells.written == "abcd" && r.window->terminals().size() == 1);
    }
    {
        // The server starts again: its terminals are gone, and nothing sent to the earlier run reaches the new one.
        Rig r;
        const TerminalId id = r.open();
        r.window->create("tab-2", "", 80, 24);
        r.window->input(id, "rm -r build\r");
        r.window->tick();                   // on the link, never read
        r.drop();
        r.start(4);
        r.window->create("tab-3", "", 80, 24);      // never sent: it is for the run it reaches
        r.relink();
        r.pump();
        CHECK(r.window->epoch() == 4 && r.shells.written.empty() && r.shells.spawned == 1);
        CHECK(r.window->terminals().size() == 1 && r.window->terminals()[0]->opener == "tab-3");
        CHECK(terminal_fate(id, epoch_of(id), r.window->epoch(), r.window->terminals()) == TerminalFate::Restarted);
        const auto refused = r.window->take_refusals();
        CHECK(refused.size() == 2 && refused[0].kind == ActionKind::Create && refused[0].opener == "tab-2" &&
              refused[0].why == kRestarted && refused[1].terminal == id);
        CHECK(r.window->unanswered() == 0);
    }
    {
        // Undo close over the link: gone from every window, then back, the same terminal, under the asker's name.
        Rig r;
        const TerminalId id = r.open();
        r.window->close(id, 600, 16);
        r.pump();
        CHECK(r.window->terminals().empty() && r.shells.closed == 0);
        r.window->reopen("tab-9");
        r.pump();
        CHECK(r.window->terminals().size() == 1 && r.window->terminals()[0]->id == id &&
              r.window->terminals()[0]->opener == "tab-9");
        r.window->input(id, "back");
        r.window->close(id, 600, 16);
        r.pump();
        CHECK(r.shells.written == "back" && r.window->terminals().empty() && r.shells.closed == 0);
        r.now_ms = 600000;
        r.pump();
        CHECK(r.shells.closed == 1);
        r.window->reopen("tab-10");
        r.pump();
        const auto refused = r.window->take_refusals();
        CHECK(refused.size() == 1 && refused[0].kind == ActionKind::Reopen && refused[0].opener == "tab-10");
    }
    {
        // A link that is not the owner's gets no shell and sees no terminal.
        Rig r;
        (void)r.open();
        r.owner = false;
        r.drop();
        r.relink();
        r.window->create("mine", "", 80, 24);
        r.pump();
        CHECK(!r.window->served() && !r.window->current() && r.shells.spawned == 1);
        const auto refused = r.window->take_refusals();
        CHECK(refused.size() == 1 && refused[0].why == kNotServed && r.window->unanswered() == 0);
    }
    {
        // The same from a peer that does not take no for an answer: nothing is done, and nothing more is said or kept.
        Rig r;
        r.window->create("tab-1", "", 80, 24);
        r.window->tick();                   // an owner's window's own frame, on the link
        std::vector<std::uint8_t> wire(4096);
        std::size_t got = 0;
        CHECK(r.pair.server_side().receive(kChannelTerminals, wire.data(), wire.size(), got).is_ok() && got > 0);
        r.owner = false;
        r.drop();
        r.relink();
        r.pump();                           // its hello, and the answer that it is not served
        for (int i = 0; i < 20; ++i) {
            r.pair.inject_window_to_server(kChannelTerminals, {wire.data(), got});
            r.server->tick();
        }
        std::vector<std::uint8_t> said(4096);
        CHECK(r.pair.window_side().receive(kChannelTerminals, said.data(), said.size(), got).is_ok() && got == 0);
        CHECK(r.shells.spawned == 0 && r.centre->client("w").applied == 0 && r.centre->client("w").refusals.empty());
        // The owner's link again: the window's numbers go on where the server's count is.
        r.owner = true;
        r.drop();
        r.relink();
        CHECK(r.open("tab-2") != 0 && r.shells.spawned == 1);
        r.owner = false;
        r.drop();
        r.relink();
        r.pump();
        r.owner = true;
        r.drop();
        r.relink();
        CHECK(r.open("tab-3") != 0 && r.shells.spawned == 2);
    }
    {
        // More refusals than one frame holds, to a window that has not been heard since: said once while they wait for
        // the link, and all of them told in the end.
        Rig r;
        const TerminalId id = r.open();
        for (int i = 0; i < 5000; ++i) r.window->input(id + 9, "x");
        r.window->tick();
        r.server->tick();
        for (int i = 0; i < 50; ++i) r.server->tick();
        std::vector<std::uint8_t> wire(4u << 20);
        std::size_t got = 0;
        CHECK(r.pair.window_side().receive(kChannelTerminals, wire.data(), wire.size(), got).is_ok());
        CHECK(got > 1000 && got < 2 * kMaxTerminalFrame);
        r.pair.inject_server_to_window(kChannelTerminals, {wire.data(), got});
        r.pump();
        r.pump();
        const auto refused = r.window->take_refusals();
        CHECK(refused.size() == 5000 && refused.back().why == kNoTerminal && r.window->unanswered() == 0);
        CHECK(r.centre->client("w").refusals.empty());
    }
    {
        // What the server said to the window before this one is not this one's.
        Rig r;
        (void)r.open();
        r.window->create("tab-2", "", 80, 24);
        r.window->tick();
        r.server->tick();                   // on the link: an answer to the first window
        r.window = std::make_unique<TerminalWindowLink>(r.pair.window_side(), "w2");
        r.window->create("tab-3", "", 80, 24);
        r.pump();
        CHECK(r.window->terminals().size() == 3 && r.window->unanswered() == 0 && r.window->take_refusals().empty());
    }
    {
        // A server that cannot start what runs its shells: the create is refused, and the next one tries again.
        Rig r;
        int asked = 0;
        r.server.reset();
        r.centre = std::make_unique<TerminalCentre>(5, [&]() -> std::unique_ptr<TerminalHost> {
            if (++asked == 1) throw std::runtime_error("no pipe");
            return std::make_unique<FakeHost>(r.shells);
        }, [] { return std::uint64_t{0}; });
        r.server = std::make_unique<TerminalServerLink>(*r.centre, r.pair.server_side(), true);
        r.drop();
        r.relink();
        r.pump();       // the window learns of the new run
        r.window->create("tab-1", "", 80, 24);
        r.pump();
        const auto refused = r.window->take_refusals();
        CHECK(refused.size() == 1 && refused[0].opener == "tab-1" && refused[0].why == kNoHost);
        CHECK(r.centre->book().terminals().empty() && r.open("tab-2") != 0 && asked == 2);
    }
    {
        // A kept shell whose end waits to be told when a reopen comes is not brought back.
        Rig r;
        const TerminalId id = r.open();
        r.window->close(id, 600, 16);
        r.pump();
        CHECK(r.window->terminals().empty() && r.centre->book().find(id) != nullptr);
        // What it does meanwhile is told to no window.
        const auto revision = r.centre->revision();
        r.shells.set(view(id, {"one", "unseen", "three"}));
        r.pump();
        CHECK(r.centre->revision() == revision);
        r.window->reopen("again");
        r.window->tick();
        r.shells.ended.emplace_back(id, "exit 0");
        r.shells.changed = true;
        r.pump();
        const auto refused = r.window->take_refusals();
        CHECK(refused.size() == 1 && refused[0].opener == "again" && refused[0].why == kNoneKept);
        CHECK(r.window->terminals().empty() && r.centre->book().terminals().empty());
    }
    {
        // A history of forty megabytes: no tick sends more than a few frames of it, one a window has not taken stops the
        // rest, and what is typed meanwhile is answered between them.
        Rig r;
        const TerminalId id = r.open();
        auto big = std::make_shared<TerminalView>(*r.window->terminals()[0]);
        auto lines = std::make_shared<std::vector<LineRef>>();
        for (std::uint32_t i = 0; i < kMaxTerminalHistory; ++i) {
            lines->push_back(std::make_shared<const std::string>(std::to_string(i) + std::string(4000, 'c')));
        }
        big->history = lines;
        r.shells.set(big);
        std::vector<std::uint8_t> wire(4u << 20);
        std::size_t got = 0;
        for (int i = 0; i < 5; ++i) r.server->tick();
        CHECK(r.pair.window_side().receive(kChannelTerminals, wire.data(), wire.size(), got).is_ok());
        CHECK(got > 0 && got <= TerminalServerLink::kFramesAhead * kMaxTerminalFrame);
        r.pair.inject_server_to_window(kChannelTerminals, {wire.data(), got});
        r.window->input(id, "meanwhile");
        for (int i = 0; i < 4; ++i) {
            r.window->tick();
            r.server->tick();
        }
        CHECK(r.shells.written == "meanwhile" && r.window->terminals()[0]->history_size() == 0);
        r.pump();
        CHECK(*r.window->terminals()[0] == *big && r.window->unanswered() == 0);
    }
    {
        // A screen larger than a frame comes whole: 300 rows of 1,000 bytes.
        Rig r;
        const TerminalId id = r.open();
        std::vector<std::string> rows;
        for (int i = 0; i < 300; ++i) rows.push_back(std::string(1000, static_cast<char>('a' + i % 26)) + std::to_string(i));
        r.shells.set(view(id, rows));
        r.pump();
        CHECK(*r.window->terminals()[0] == *r.shells.views[0]);
        // A row longer than a frame carries is sent empty, and the rest stands.
        rows[7] = std::string(60000, 'z');
        r.shells.set(view(id, rows));
        r.pump();
        CHECK(r.window->terminals()[0]->lines[7]->empty() && *r.window->terminals()[0]->lines[8] == rows[8]);
    }
    {
        // Bytes that are no frame: the window's end and the server's both start afresh, and what was typed is kept.
        Rig r;
        const TerminalId id = r.open();
        const std::uint8_t junk[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        r.pair.inject_server_to_window(kChannelTerminals, junk);
        r.window->input(id, "a");
        r.pump();
        CHECK(r.shells.written == "a" && r.window->terminals().size() == 1);
        r.pair.inject_window_to_server(kChannelTerminals, junk);
        r.window->input(id, "b");
        r.pump();
        r.pump();
        CHECK(r.shells.written == "ab" && r.window->terminals().size() == 1);
        // A server that only ever sends what cannot be read is not asked for ever.
        for (int i = 0; i < 4; ++i) {
            r.pair.drop_channel_queues(kChannelTerminals);
            r.pair.inject_server_to_window(kChannelTerminals, junk);
            r.window->tick();
        }
        std::uint8_t wire[4096];
        std::size_t got = 1;
        r.pair.drop_channel_queues(kChannelTerminals);
        r.window->tick();
        CHECK(r.pair.server_side().receive(kChannelTerminals, wire, sizeof wire, got).is_ok() && got == 0);
        // Until the person asks for something again.
        r.server = std::make_unique<TerminalServerLink>(*r.centre, r.pair.server_side(), true);
        r.window->input(id, "c");
        r.pump();
        CHECK(r.shells.written == "abc" && r.window->current());
    }
}

}  // namespace

int main() {
    test_book();
    test_undo();
    test_modes();
    test_paint();
    test_history();
    test_fate();
    test_link();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("app_terminals_test: ok\n");
    return 0;
}
