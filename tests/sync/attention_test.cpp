// Unit tests of attention (src/sync/attention.h, models/Attention.tla): the server's marks and what each window views,
// the turn's end read as a question or a long turn, the window's view reports and its notifications, the hub's part
// (an AI's reply, an error in plain words, a turn's end, a window's View, a window gone), and the marks and the view
// on the wire. Logic only: the clock is an argument, the store is in memory, nothing runs.

#include <cstdio>
#include <string>
#include <vector>

#include "sync/attention.h"
#include "sync/hub.h"
#include "sync/sessions.h"

namespace {

using namespace nexus;
using namespace nexus::sync;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

void desk_marks_only_what_no_window_views() {
    AttentionDesk d;
    // A plain reply (reason 1, Posted on the wire, never sent now) marks nothing: there is no unread badge.
    CHECK(!d.event(1, static_cast<AttentionReason>(1), "hello") && d.mark(1).level == AttentionLevel::None);
    CHECK(d.event(1, AttentionReason::Question, "Shall I merge?"));
    CHECK(d.mark(1).level == AttentionLevel::NeedsYou && d.mark(1).reason == AttentionReason::Question);
    CHECK(d.mark(1).text == "Shall I merge?" && d.mark(1).seq == 1);
    // The Studio views session 1: cleared, for every window (one mark, the server's).
    CHECK(d.view("studio", 1) == std::vector<SessionId>{1});
    CHECK(d.mark(1).level == AttentionLevel::None);
    // While viewed nothing marks it; another session is marked as before.
    CHECK(!d.event(1, AttentionReason::Failed, "error"));
    CHECK(d.mark(1).level == AttentionLevel::None);
    CHECK(d.event(2, AttentionReason::Finished, "done"));
    // The MacBook views session 2: its mark goes; the Studio still views 1.
    CHECK(d.view("macbook", 2) == std::vector<SessionId>{2});
    CHECK(d.viewing("studio") == 1 && d.viewing("macbook") == 2 && d.viewers() == 2);
    // The Studio hides (views none): session 1 is marked again by its next question.
    CHECK(d.view("studio", 0).empty());
    CHECK(d.viewing("studio") == 0 && !d.viewed(1));
    CHECK(d.event(1, AttentionReason::Question, "x?"));
    // A window gone views nothing.
    d.gone("macbook");
    CHECK(!d.viewed(2) && d.event(2, AttentionReason::Failed, "y"));
    // Sequence numbers only rise.
    CHECK(d.mark(2).seq > d.mark(1).seq);
    // Session 0 and a reason of None mark nothing.
    CHECK(!d.event(0, AttentionReason::Question, "?") && !d.event(3, AttentionReason::None, ""));
}

void questions_and_long_turns() {
    CHECK(asksQuestion("Shall I open the PR?"));
    CHECK(asksQuestion("Done.\n\nWhich do you prefer, A or B?\n"));
    CHECK(asksQuestion("**Should I go ahead?**"));
    CHECK(asksQuestion("Ready to merge (yes?)"));
    CHECK(asksQuestion("\xE3\x81\x84\xE3\x81\x84\xEF\xBC\x9F"));   // a full-width question mark
    CHECK(!asksQuestion("Merged. Is it what you wanted? It is."));
    CHECK(!asksQuestion("All done."));
    CHECK(!asksQuestion(""));
    CHECK(turnEnded("Should I?", 1, 120'000) == AttentionReason::Question);
    CHECK(turnEnded("Done.", 120'000, 120'000) == AttentionReason::Finished);
    CHECK(turnEnded("Done.", 119'999, 120'000) == AttentionReason::None);
    CHECK(turnEnded("Done.", 999'999'999, 0) == AttentionReason::None);     // no long turns
    // The excerpt is the last line, cut between characters.
    CHECK(excerpt("one\ntwo?\n") == "two?");
    const std::string long_(300, 'a');
    CHECK(excerpt(long_).size() == kAttentionTextBytes);
    std::string accents;
    for (int i = 0; i < 150; ++i) accents += "\xC3\xA9";
    const std::string cut = excerpt(accents);
    CHECK(cut.size() == kAttentionTextBytes && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0x80);
}

void reporter_sends_on_change_and_mends_once() {
    AttentionReporter r;
    // Not connected: nothing.
    CHECK(!r.step(5, 0, 1, false));
    // First frame, viewing nothing, server believes nothing: nothing to say.
    CHECK(!r.step(0, 0, 1, true));
    // The person shows the window on session 5.
    auto s = r.step(5, 0, 1, true);
    CHECK(s && *s == 5);
    r.sent(5, 1);
    // Until the server applies action 1, nothing more, whatever it believes.
    CHECK(!r.step(5, 0, 1, true));
    // Applied (next action 2) and believed: quiet.
    CHECK(!r.step(5, 5, 2, true));
    // The server restarted (or the link was made anew): it believes 0 having applied 1. Mended once.
    s = r.step(5, 0, 2, true);
    CHECK(s && *s == 5);
    r.sent(5, 2);
    CHECK(!r.step(5, 0, 2, true));      // not yet applied
    CHECK(!r.step(5, 0, 3, true));      // applied, still believes 0 (refused): no loop
    CHECK(!r.step(5, 0, 4, true));
    // A switch of tab is always said.
    s = r.step(7, 0, 4, true);
    CHECK(s && *s == 7);
    r.sent(7, 4);
    // Hidden: 0.
    s = r.step(0, 7, 5, true);
    CHECK(s && *s == 0);
    r.sent(0, 5);
    // A server from before views (nextAction 0) never gets a mend.
    AttentionReporter old;
    s = old.step(3, 0, 0, true);
    CHECK(s && *s == 3);
    old.sent(3, 1);
    CHECK(!old.step(3, 0, 0, true));
}

NotifySession needs(SessionId id, std::string ai, std::uint64_t seq, AttentionReason why = AttentionReason::Question) {
    return {id, std::move(ai), AttentionMark{AttentionLevel::NeedsYou, why, seq, "Shall I?"}};
}

void notifier_posts_once_rate_limited_and_withdraws() {
    AttentionNotifier n;
    NotifyRules rules;
    rules.minIntervalMs = 60'000;
    // The first state after launch primes: its marks are from before.
    auto st = n.step({needs(1, "ada", 3)}, 0, 1000, rules);
    CHECK(st.post.empty() && st.withdraw.empty());
    // A new event of ada's: posted.
    st = n.step({needs(1, "ada", 4)}, 0, 2000, rules);
    CHECK(st.post.size() == 1 && st.post[0].session == 1 && st.post[0].ai == "ada" &&
          st.post[0].reason == AttentionReason::Question && st.post[0].seq == 4);
    // The same event again: not posted twice.
    CHECK(n.step({needs(1, "ada", 4)}, 0, 3000, rules).post.empty());
    // Another of ada's within the interval: counted seen, not posted (no burst later).
    CHECK(n.step({needs(1, "ada", 5)}, 0, 30'000, rules).post.empty());
    CHECK(n.step({needs(1, "ada", 5)}, 0, 90'000, rules).post.empty());
    // Another AI is its own interval.
    st = n.step({needs(1, "ada", 5), needs(2, "bo", 6, AttentionReason::Failed)}, 0, 31'000, rules);
    CHECK(st.post.size() == 1 && st.post[0].ai == "bo" && st.post[0].reason == AttentionReason::Failed);
    // The attended session is never notified; a quiet AI never; notifications off, never.
    const std::vector<NotifySession> standing = {needs(1, "ada", 5), needs(2, "bo", 6, AttentionReason::Failed)};
    const auto with = [&](NotifySession s) {
        auto all = standing;
        all.push_back(std::move(s));
        return all;
    };
    st = n.step(with(needs(3, "dee", 7)), 3, 200'000, rules);
    CHECK(st.post.empty() && st.withdraw.empty());
    rules.quiet = {"emma"};
    CHECK(n.step(with(needs(4, "emma", 8)), 0, 200'000, rules).post.empty());
    rules.enabled = false;
    CHECK(n.step(with(needs(5, "cy", 9)), 0, 200'000, rules).post.empty());
    rules.enabled = true;
    // Read on another window: the marks clear, and the notifications standing are withdrawn.
    st = n.step({}, 0, 400'000, rules);
    CHECK((st.withdraw == std::vector<SessionId>{1, 2}));
    CHECK(n.step({}, 0, 400'001, rules).withdraw.empty());
}

// A window outlives a server: a restart (or a build swap) starts a new desk, which numbers its marks from 0 again. The
// window's notifier forgets the old run's seqs on the new run, its first state posts nothing (as a launch's), and the
// new run's next event is posted. Red with serverRun a no-op: the new desk's seq 1 is at or below the 2 seen before.
void notifier_starts_over_on_a_new_server_run() {
    NotifyRules rules;
    rules.minIntervalMs = 0;
    const auto state = [](const AttentionDesk& desk) {
        std::vector<NotifySession> out;
        for (SessionId s : {SessionId{1}, SessionId{2}})
            if (desk.mark(s).level != AttentionLevel::None) out.push_back({s, "ada", desk.mark(s)});
        return out;
    };
    AttentionNotifier n;
    AttentionDesk first;
    n.serverRun(0x1111);
    CHECK(first.event(1, AttentionReason::Question, "a?") && first.event(1, AttentionReason::Question, "b?"));
    CHECK(n.step(state(first), 0, 1, rules).post.empty());              // the launch's first state: from before
    CHECK(first.event(2, AttentionReason::Question, "c?"));
    auto st = n.step(state(first), 0, 2, rules);
    CHECK(st.post.size() == 1 && st.post[0].session == 2 && st.post[0].seq == 3);
    CHECK(n.run() == 0x1111 && n.seen(1) == 2 && n.seen(2) == 3);
    // The same run on a new link: nothing forgotten, nothing posted again.
    n.serverRun(0x1111);
    CHECK(n.step(state(first), 0, 3, rules).post.empty() && n.seen(1) == 2);

    // The server starts again: a new desk, a new run. A mark already there when the window first hears the new run is
    // not posted (no burst on a reconnect); the next one is, though its seq is below the old run's.
    AttentionDesk second;
    CHECK(second.event(2, AttentionReason::Question, "d?") && second.mark(2).seq == 1);
    n.serverRun(0x2222);
    CHECK(n.run() == 0x2222 && n.seen(1) == 0 && n.seen(2) == 0);
    st = n.step(state(second), 0, 4, rules);
    CHECK(st.post.empty() && n.seen(2) == 1);
    CHECK(st.withdraw.empty());                                          // session 2 is still marked: it stands
    CHECK(second.event(1, AttentionReason::Question, "e?") && second.mark(1).seq == 2);
    st = n.step(state(second), 0, 5, rules);
    CHECK(st.post.size() == 1 && st.post[0].session == 1 && st.post[0].seq == 2 && st.post[0].text == "e?");
    CHECK(second.event(2, AttentionReason::Finished, "f") && second.mark(2).seq == 3);
    st = n.step(state(second), 0, 6, rules);
    CHECK(st.post.size() == 1 && st.post[0].session == 2 && st.post[0].seq == 3);
}

SessionId ensureOne(Hub& hub, const std::string& ai) {
    Action a;
    a.kind = ActionKind::Ensure;
    a.aiName = ai;
    hub.apply(a);
    return hub.state().first(ai)->id;
}

Action viewOf(std::uint64_t num, SessionId session) {
    Action a;
    a.num = num;
    a.kind = ActionKind::View;
    a.session = session;
    return a;
}

SessionChange change(EntryRef entry) {
    SessionChange c;
    c.entry = std::move(entry);
    return c;
}

EntryRef reply(const std::string& text) {
    return std::make_shared<const SessionEntry>(SessionEntry{EntryKind::AI, text, true});
}

void hub_marks_clears_and_tells_each_window() {
    MemoryStore store;
    Hub hub(store);
    std::uint64_t now = 1'000'000;
    hub.attentionWith([&] { return now; });
    const SessionId ada = ensureOne(hub, "ada");
    const SessionId bo = ensureOne(hub, "bo");
    // ada replies while no window views her: no mark (there is no unread badge).
    CHECK(hub.commit(ada, {change(reply("Working on it."))}));
    CHECK(hub.state().find(ada)->attention.level == AttentionLevel::None);
    // A failure marks her; the Studio views ada: cleared, and the MacBook's state says so too; each window's own view
    // in its state.
    auto adaFailed = std::make_shared<SessionEntry>();
    adaFailed->kind = EntryKind::Notice;
    adaFailed->text = "Ada's Codex stopped responding.\n\nada's driver reports: x";
    adaFailed->detailStart = static_cast<std::uint32_t>(adaFailed->text.find("\n\n") + 2);
    CHECK(hub.commit(ada, {change(adaFailed)}));
    CHECK(hub.state().find(ada)->attention.level == AttentionLevel::NeedsYou);
    CHECK(hub.stateFor({}, "macbook").find(ada)->attention.level == AttentionLevel::NeedsYou);
    std::string why;
    CHECK(hub.apply(viewOf(1, ada), &why, "studio"));
    CHECK(store.applied("studio") == 1);
    CHECK(hub.state().find(ada)->attention.level == AttentionLevel::None);
    CHECK(hub.stateFor({}, "macbook").find(ada)->attention.level == AttentionLevel::None);
    CHECK(hub.stateFor({}, "studio").viewing() == ada && hub.stateFor({}, "macbook").viewing() == 0);
    // bo's turn: Busy, then Idle with a question after 10 s: NeedsYou, with the question as its text.
    CHECK(hub.setActivity(bo, Activity::Busy));
    now += 10'000;
    CHECK(hub.commit(bo, {change(reply("I found two fixes.\nWhich one should I land?"))}));
    CHECK(hub.setActivity(bo, Activity::Idle));
    AttentionMark m = hub.state().find(bo)->attention;
    CHECK(m.level == AttentionLevel::NeedsYou && m.reason == AttentionReason::Question &&
          m.text == "Which one should I land?");
    // A long turn without a question: Finished (the shipped policy's 120 s).
    CHECK(hub.apply(viewOf(1, bo), &why, "macbook"));
    CHECK(hub.apply(viewOf(2, 0), &why, "macbook"));
    CHECK(hub.setActivity(bo, Activity::Working));
    now += 121'000;
    CHECK(hub.commit(bo, {change(reply("Done: all green."))}));
    CHECK(hub.setActivity(bo, Activity::Idle));
    m = hub.state().find(bo)->attention;
    CHECK(m.level == AttentionLevel::NeedsYou && m.reason == AttentionReason::Finished);
    // A short turn that asks nothing leaves it as it was (no mark).
    CHECK(hub.apply(viewOf(3, bo), &why, "macbook"));
    CHECK(hub.apply(viewOf(4, 0), &why, "macbook"));
    CHECK(hub.setActivity(bo, Activity::Busy));
    now += 1'000;
    CHECK(hub.commit(bo, {change(reply("Done."))}));
    CHECK(hub.setActivity(bo, Activity::Idle));
    CHECK(hub.state().find(bo)->attention.level == AttentionLevel::None);
    // An error told in plain words (an entry with a detail): NeedsYou, its plain sentence the text.
    auto failed = std::make_shared<SessionEntry>();
    failed->kind = EntryKind::Notice;
    failed->text = "Bo's Codex stopped responding. Your next message starts it again.\n\nbo's driver reports: x";
    failed->detailStart = static_cast<std::uint32_t>(failed->text.find("\n\n") + 2);
    CHECK(hub.commit(bo, {change(failed)}));
    m = hub.state().find(bo)->attention;
    CHECK(m.level == AttentionLevel::NeedsYou && m.reason == AttentionReason::Failed &&
          m.text == "Bo's Codex stopped responding. Your next message starts it again.");
    // A plain notice (a setting) is no event.
    CHECK(hub.apply(viewOf(5, bo), &why, "macbook"));
    CHECK(hub.apply(viewOf(6, 0), &why, "macbook"));
    CHECK(hub.commit(bo, {change(std::make_shared<const SessionEntry>(
        SessionEntry{EntryKind::Notice, "Model: x", true}))}));
    CHECK(hub.state().find(bo)->attention.level == AttentionLevel::None);
    // A view of a session the server does not hold: refused, counted, and the window views nothing.
    CHECK(!hub.apply(viewOf(2, 99), &why, "studio"));
    CHECK(store.applied("studio") == 2 && hub.stateFor({}, "studio").viewing() == 0);
    // The Studio views ada again; then its link ends: ada is marked again by her next failure.
    CHECK(hub.apply(viewOf(3, ada), &why, "studio"));
    CHECK(hub.commit(ada, {change(adaFailed)}));
    CHECK(hub.state().find(ada)->attention.level == AttentionLevel::None);
    hub.windowGone("studio");
    CHECK(hub.commit(ada, {change(adaFailed)}));
    CHECK(hub.state().find(ada)->attention.level == AttentionLevel::NeedsYou);
}

void wire_carries_marks_view_and_detail() {
    auto view = std::make_shared<SessionView>();
    view->id = 4;
    view->info.aiName = "ada";
    view->attention = AttentionMark{AttentionLevel::NeedsYou, AttentionReason::Finished, 12, "All green."};
    view->entries.push_back(std::make_shared<const SessionEntry>(
        SessionEntry{EntryKind::Notice, "Plain.\n\ntechnical", true, 0, 8}));
    // An AI text that goes on the block before it: the flag rides the wire (EntryChange.continues).
    view->entries.push_back(std::make_shared<const SessionEntry>(
        SessionEntry{EntryKind::AI, "](f), done.", true, 0, 0, false, true}));
    Sessions server({view});
    server.setViewing(4);
    Sessions window;
    window.apply_string(server.init_diff());
    const SessionView* got = window.find(4);
    CHECK(got != nullptr && got->attention == view->attention);
    CHECK(got != nullptr && got->entries.size() == 2 && got->entries[0]->detailStart == 8);
    CHECK(got != nullptr && got->entries.size() == 2 && !got->entries[0]->continues && got->entries[1]->continues);
    CHECK(window.viewing() == 4);
    CHECK(window == server);
    // The mark cleared: the diff says so, and nothing else changed.
    auto cleared = std::make_shared<SessionView>(*view);
    cleared->attention = {};
    Sessions next({cleared});
    next.setViewing(0);
    const std::string diff = next.diff_from(server);
    CHECK(!diff.empty());
    window.apply_string(diff);
    CHECK(window.find(4)->attention.level == AttentionLevel::None && window.viewing() == 0);
    // A view report rides as its own kind.
    Actions up;
    up.add(viewOf(0, 4));
    const auto parsed = Actions::parse(up.init_diff());
    CHECK(parsed.size() == 1 && parsed[0].kind == ActionKind::View && parsed[0].session == 4);
    // A state file never holds a window's view.
    Sessions read;
    std::string why;
    CHECK(readStateFile(stateFile(server), &read, &why) && read.viewing() == 0);
}

} // namespace

int main() {
    desk_marks_only_what_no_window_views();
    questions_and_long_turns();
    reporter_sends_on_change_and_mends_once();
    notifier_posts_once_rate_limited_and_withdraws();
    notifier_starts_over_on_a_new_server_run();
    hub_marks_clears_and_tells_each_window();
    wire_carries_marks_view_and_detail();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("attention_test: ok\n");
    return 0;
}
