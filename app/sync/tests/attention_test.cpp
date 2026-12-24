// Unit tests of attention (app/sync/attention.h, models/AppAttention.tla): the server's marks and what each window views,
// the turn's end read as a question or a long turn, the window's view reports and its notifications, and the marks
// on the wire. v1's cases of the hub are app/tests/engine_attention_unit_test.cpp's. Logic only: the clock is an
// argument, nothing runs.

#include <cstdio>
#include <string>
#include <vector>

#include "attention.h"
#include "attention_record.h"
#include "sync_facts.h"

namespace {

using namespace nexus::app;
using namespace nexus::app::sync;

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

void records_survive_the_wire() {
    const AttentionRecord rec{4, {AttentionLevel::NeedsYou, AttentionReason::Failed, 12, "All green."}, "usage-limit"};
    const store::Bytes bytes = encode_attention_record(rec);
    AttentionRecord back;
    CHECK(decode_attention_record(bytes, back) && back == rec);
    for (std::size_t n = 0; n < bytes.size(); ++n) CHECK(!decode_attention_record(store::ByteSpan(bytes.data(), n), back));
    // A level or a reason this build does not know (v1's 1 among them) is no mark: refused, so nothing is shown.
    store::Bytes odd = bytes;
    odd[9] = 1;
    CHECK(!decode_attention_record(odd, back));
    CHECK(sync_facts_kind(kKindAttention));
    store::Record row;
    row.value = bytes;
    const auto facts = record_facts_json(kKindAttention, row);
    CHECK(facts && facts->find("\"reason\":\"failed\"") != std::string::npos &&
          facts->find("\"code\":\"usage-limit\"") != std::string::npos);
    std::uint64_t value = 0;
    CHECK(decode_attention_number(encode_attention_number(77), value) && value == 77);
}

} // namespace

int main() {
    desk_marks_only_what_no_window_views();
    questions_and_long_turns();
    reporter_sends_on_change_and_mends_once();
    notifier_posts_once_rate_limited_and_withdraws();
    notifier_starts_over_on_a_new_server_run();
    records_survive_the_wire();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("attention_test: ok\n");
    return 0;
}
