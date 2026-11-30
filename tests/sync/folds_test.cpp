// Bus message folds (src/sync/folds.h): the server's table and its bound, the window's choices kept until the server
// applied them, the server deciding a SetFold (Hub), the folds riding the sessions diff in schema's tables and never in
// the older formats, a fold sent on an older link going as a refused stop, and the mirror giving each entry its index
// on the server (Entry::origin), which the folds and the find bar key by. Pure logic: no time, no sockets.

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "model.h"
#include "sync/actions.h"
#include "sync/folds.h"
#include "sync/hub.h"
#include "sync/mirror.h"
#include "sync/sessions.h"

namespace {

using namespace nexus;
using namespace nexus::sync;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}
#define CHECK(x) check((x), #x, __LINE__)

EntryRef entry(EntryKind kind, std::string text) {
    return std::make_shared<const SessionEntry>(SessionEntry{kind, std::move(text), true});
}

void tableKeepsIndexOrderAndItsBound() {
    FoldTable table(3);
    table.set(5, true);
    table.set(1, false);
    table.set(3, true);
    CHECK((table.folds() == std::vector<Fold>{{1, false}, {3, true}, {5, true}}));
    table.set(3, false);
    CHECK((table.folds() == std::vector<Fold>{{1, false}, {3, false}, {5, true}}));
    table.set(7, true);    // past the bound the oldest message goes back to its default
    CHECK((table.folds() == std::vector<Fold>{{3, false}, {5, true}, {7, true}}));
    CHECK(FoldTable().folds().empty() && FoldTable::kMaxFolds == 4096);
}

void viewKeepsAChoiceUntilTheServerAppliedIt() {
    FoldView view;
    CHECK(view.collapsed(4, true) && !view.collapsed(4, false));
    view.choose(4, false, 7);                     // expanded, sent as action 7
    CHECK(!view.collapsed(4, true));
    view.server({}, 7);                           // a state from before action 7: the choice stays
    CHECK(!view.collapsed(4, true) && view.pending() == 1);
    view.server({{4, false}}, 8);                 // applied
    CHECK(!view.collapsed(4, true) && view.pending() == 0);
    view.server({{4, true}}, 9);                  // another window collapsed it since: this one shows that
    CHECK(view.collapsed(4, false));
    view.choose(FoldView::key(0, 2), false, 0);   // the window's own entry: its choice alone, kept
    view.server({}, 10);
    CHECK(!view.collapsed(FoldView::key(0, 2), true));
    CHECK(FoldView::key(5, 9) == 4 && (FoldView::key(0, 9) & FoldView::kLocalKey));
    view.clear();
    CHECK(view.collapsed(4, true) && view.collapsed(FoldView::key(0, 2), true));
}

void hubKeepsFoldsOfBusMessagesOnly() {
    MemoryStore store;
    Hub hub(store);
    std::string why;
    CHECK(hub.apply(Action{0, ActionKind::Ensure, 0, "ada", {}, {}}));
    const SessionId id = 1;
    SessionChange bus;
    bus.entry = entry(EntryKind::Bus, "nexus/emma\nStatus\n\nAll green.");
    CHECK(store.commit(id, {bus}, "", 0, &why));
    CHECK(hub.apply(Action{1, ActionKind::Send, id, "", "hello", {}}, &why, "w"));   // refreshes the state
    const auto fold = [&](std::uint64_t num, std::uint64_t index, const char* text) {
        Action a{num, ActionKind::SetFold, id, "", text, {}};
        a.request = index;
        return hub.apply(a, &why, "w");
    };
    CHECK(fold(2, 0, "expanded"));
    const SessionView* v = hub.state().find(id);
    CHECK(v && (v->folds == std::vector<Fold>{{0, false}}));
    CHECK(!fold(3, 1, "collapsed") && why.find("not a bus message") != std::string::npos);
    CHECK(!fold(4, 0, "open") && why.find("collapsed") != std::string::npos);
    CHECK(!fold(5, 99, "collapsed"));
    CHECK(store.applied("w") == 5);               // each refused fold is counted, so the window's choice settles
    CHECK(fold(6, 0, "collapsed"));
    CHECK((hub.state().find(id)->folds == std::vector<Fold>{{0, true}}));
    Action other{7, ActionKind::SetFold, 42, "", "collapsed", {}};
    CHECK(!hub.apply(other, &why, "w") && store.applied("w") == 7);
}

Sessions withFolds(std::uint32_t format) {
    auto v = std::make_shared<SessionView>();
    v->id = 3;
    v->info = SessionInfo{"ada", "claude", {}, {}, {}};
    v->entries = {entry(EntryKind::Bus, "nexus/emma\nStatus\n\nAll green."), entry(EntryKind::AI, "ok")};
    v->folds = {{0, true}, {7, false}};
    Sessions s({v});
    s.setFormat(format);
    return s;
}

void foldsRideTheTablesOnly() {
    for (std::uint32_t format = 1; format <= kStateFormat; ++format) {
        const Sessions sent = withFolds(format);
        Sessions got;
        got.setFormat(format);
        got.apply_string(sent.init_diff());
        const auto* v = got.find(3);
        CHECK(v != nullptr);
        if (!v) continue;
        if (format >= kTablesFormat) CHECK((v->folds == std::vector<Fold>{{0, true}, {7, false}}));
        else CHECK(v->folds.empty());
        // A change of folds alone is a change of the session, which the next diff carries.
        Sessions next = withFolds(format);
        auto changed = std::make_shared<SessionView>(*next.find(3));
        changed->folds = {{0, false}};
        Sessions after({changed});
        after.setFormat(format);
        CHECK(after.diff_from(sent).size() != 0);
        if (format >= kTablesFormat) {
            got.apply_string(after.diff_from(sent));
            CHECK((got.find(3)->folds == std::vector<Fold>{{0, false}}));
        }
    }
}

void anOlderLinkCarriesNoFold() {
    for (std::uint32_t format = 1; format <= kStateFormat; ++format) {
        Actions sent;
        sent.setFormat(format);
        Action a{0, ActionKind::SetFold, 3, "", "collapsed", {}};
        a.request = 4;
        sent.add(a);
        Actions got;
        got.setFormat(format);
        got.apply_string(sent.init_diff());
        CHECK(got.held().size() == 1);
        if (got.held().empty()) continue;
        const Action& b = got.held().front();
        if (format >= kTablesFormat) CHECK(b.kind == ActionKind::SetFold && b.request == 4 && b.text == "collapsed" && b.session == 3);
        else CHECK(b.kind == ActionKind::Stop && b.session == 0);
    }
}

void mirrorGivesEachEntryItsServerIndex() {
    Model m({{"ada", "m"}});
    Mirror mirror;
    auto v = std::make_shared<SessionView>();
    v->id = 1;
    v->info = SessionInfo{"ada", "claude", {}, {}, {}};
    v->first = 4;
    v->entries = {entry(EntryKind::Person, "hi"), entry(EntryKind::Bus, "nexus/emma\nStatus\n\nAll green.")};
    mirror.apply(m, Sessions({v}));
    const auto& t = m.tab(0).transcript;
    CHECK(t.size() == 3);   // the notice of the four not shown, then the two
    if (t.size() != 3) return;
    CHECK(t[0].origin == 0 && t[1].origin == 5 && t[2].origin == 6 && t[2].kind == EntryKind::Bus);
}

} // namespace

int main() {
    tableKeepsIndexOrderAndItsBound();
    viewKeepsAChoiceUntilTheServerAppliedIt();
    hubKeepsFoldsOfBusMessagesOnly();
    foldsRideTheTablesOnly();
    anOlderLinkCarriesNoFold();
    mirrorGivesEachEntryItsServerIndex();
    if (failures) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("folds: table, window choices, hub, wire and mirror origins\n");
    return 0;
}
