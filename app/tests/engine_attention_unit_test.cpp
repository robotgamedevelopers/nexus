// What marks a session for the person and what clears it (app/engine/attention_facts.h): v1.0.80's hub cases
// (tests/sync/attention_test.cpp hub_marks_clears_and_tells_each_window) over a store in memory and a given clock.
#include "app/engine/attention_facts.h"

#include "app/store/fs.h"
#include "app/sync/attention_record.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>

namespace {

using namespace nexus::app;
using sync::AttentionReason;
using Item = drivers::SessionSnapshot::TranscriptItem;

#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        if (!(cond)) {                                                                               \
            std::fprintf(stderr, "ATTENTION UNIT FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                                            \
        }                                                                                            \
    } while (0)

std::optional<sync::AttentionRecord> mark(const store::Store& st, std::uint64_t sid) {
    const auto rec = st.get(sync::kKindAttention, std::to_string(sid));
    if (!rec) return std::nullopt;
    sync::AttentionRecord out;
    CHECK(sync::decode_attention_record(rec->value, out) && out.session_id == sid);
    return out;
}

std::uint64_t viewed(const store::Store& st, const std::string& client) {
    const auto rec = st.get(sync::kKindWindowView, client);
    std::uint64_t sid = 0;
    if (rec) CHECK(sync::decode_attention_number(rec->value, sid));
    return sid;
}

struct Session {
    std::uint64_t id;
    drivers::SessionSnapshot snap;
    engine::AttentionFacts& facts;
    std::uint64_t& now;

    void poll(drivers::SessionActivity a) {
        facts.session_polled(snap, id, a, now);
        CHECK(facts.flush().is_ok());
    }
    void say(Item::Kind kind, const std::string& text) {
        Item item;
        item.kind = kind;
        item.text = text;
        snap.transcript.push_back(std::move(item));
    }
    void turn(const std::string& reply, std::uint64_t ms) {
        ++snap.next_turn;
        say(Item::Kind::UserPrompt, "go");
        poll(drivers::SessionActivity::Busy);
        now += ms;
        say(Item::Kind::AiText, reply);
        poll(drivers::SessionActivity::Idle);
    }
};

}  // namespace

int main() {
    store::MemFs fs;
    store::OpenOptions opts;
    opts.create_if_missing = true;
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(fs, "/state", opts, st).is_ok());

    std::uint64_t now = 1'000'000;
    engine::AttentionFacts facts(*st, [] { return std::uint64_t{120'000}; },
                                 [](std::uint64_t sid) { return sid == 1 || sid == 2; });
    CHECK(facts.open(7).is_ok());
    Session ada{1, {}, facts, now};
    Session bo{2, {}, facts, now};

    const auto view = [&](const char* client, std::uint64_t sid) {
        return facts.view(client, sid).is_ok() && facts.flush().is_ok();
    };

    // What a session came with is from before the server opened: no mark.
    ada.say(Item::Kind::AiText, "Shall I?");
    ada.poll(drivers::SessionActivity::Idle);
    bo.poll(drivers::SessionActivity::Idle);
    ada.poll(drivers::SessionActivity::Idle);
    CHECK(!mark(*st, 1) && !mark(*st, 2));

    // A short turn that asks nothing marks nothing; a question does, with its last line.
    bo.turn("Done.", 1'000);
    CHECK(!mark(*st, 2));
    bo.turn("I found two fixes.\nWhich one should I land?", 10'000);
    auto m = mark(*st, 2);
    CHECK(m && m->mark.reason == AttentionReason::Question && m->mark.text == "Which one should I land?");
    const auto first_seq = m->mark.seq;

    // A window views it: cleared for all, and the server says what that window views, and no other.
    CHECK(view("studio", 2));
    CHECK(!mark(*st, 2) && viewed(*st, "studio") == 2 && viewed(*st, "laptop") == 0);
    // While viewed nothing marks it.
    bo.turn("Shall I?", 1'000);
    CHECK(!mark(*st, 2));
    CHECK(view("studio", 0) && viewed(*st, "studio") == 0);
    // The question was read. A turn of another AI's message, or of a timer, in which the AI writes nothing asks nothing anew.
    ++bo.snap.next_turn;
    bo.say(Item::Kind::Bus, "nexus/ada\nLanded.");
    bo.poll(drivers::SessionActivity::Busy);
    bo.poll(drivers::SessionActivity::Idle);
    CHECK(!mark(*st, 2));

    // A long turn without a question.
    bo.turn("Done: all green.", 121'000);
    m = mark(*st, 2);
    CHECK(m && m->mark.reason == AttentionReason::Finished && m->mark.seq > first_seq);

    // A turn that breaks the session (a lost network, a crash) marks nothing, whatever it said: the cursor shows it.
    ++ada.snap.next_turn;
    ada.poll(drivers::SessionActivity::Busy);
    ada.say(Item::Kind::AiText, "Shall I try again?");
    ada.poll(drivers::SessionActivity::Down);
    ada.poll(drivers::SessionActivity::Idle);
    CHECK(!mark(*st, 1));
    // v2's manager shows a session idle again after most errors: the error itself is what says the turn broke.
    ada.snap.last_turn_errored = true;
    ada.turn("Shall I try once more?", 500'000);
    CHECK(!mark(*st, 1));
    ada.snap.last_turn_errored = false;
    // A failure the person is told of marks with its code, for the script to word, and idle polls add nothing.
    facts.failed(1, "setting_refused");
    ada.poll(drivers::SessionActivity::Idle);
    m = mark(*st, 1);
    CHECK(m && m->mark.reason == AttentionReason::Failed && m->code == "setting_refused" && m->mark.text.empty());
    const auto version = st->get(sync::kKindAttention, "1")->version;
    ada.poll(drivers::SessionActivity::Idle);
    CHECK(st->get(sync::kKindAttention, "1")->version == version);

    // One that is told in the conversation, with its technical text under it, marks with its plain sentence; a plain notice
    // marks nothing.
    CHECK(view("laptop", 1) && view("laptop", 0) && !mark(*st, 1));
    ada.say(Item::Kind::Notice, "Switched to home");
    ada.poll(drivers::SessionActivity::Idle);
    CHECK(!mark(*st, 1));
    Item told;
    told.text = "Ada has no such model.\n\nada's driver reports: no.";
    told.detail_start = 24;
    ada.snap.transcript.push_back(std::move(told));
    ada.poll(drivers::SessionActivity::Idle);
    m = mark(*st, 1);
    CHECK(m && m->mark.reason == AttentionReason::Failed && m->mark.text == "Ada has no such model." && m->code.empty());

    // A session that is closed wants nobody.
    facts.closed(1);
    CHECK(facts.flush().is_ok() && !mark(*st, 1));
    ada.poll(drivers::SessionActivity::Idle);
    CHECK(!mark(*st, 1));

    // A turn that opened and ended between two polls is still a turn.
    CHECK(view("laptop", 1) && view("laptop", 0) && !mark(*st, 1));
    ++ada.snap.next_turn;
    ada.say(Item::Kind::UserPrompt, "go");
    ada.say(Item::Kind::AiText, "Ready?");
    ada.poll(drivers::SessionActivity::Idle);
    m = mark(*st, 1);
    CHECK(m && m->mark.reason == AttentionReason::Question);

    // A write that fails is owed: the mark a view cleared goes from the store with the next that can be written.
    facts.fail_writes_for_test = true;
    CHECK(facts.view("laptop", 1).is_ok() && !facts.flush().is_ok());
    CHECK(mark(*st, 1) && viewed(*st, "laptop") == 0);
    facts.fail_writes_for_test = false;
    CHECK(facts.flush().is_ok() && !mark(*st, 1) && viewed(*st, "laptop") == 1);

    // A view of a session the server does not hold is refused, and the window then views nothing.
    CHECK(!facts.view("laptop", 99).is_ok() && facts.flush().is_ok() && viewed(*st, "laptop") == 0);

    // A link that ends takes its windows' views with it, and the session is marked again.
    CHECK(view("studio", 1));
    facts.link_ended();
    CHECK(facts.flush().is_ok() && viewed(*st, "studio") == 0);
    ada.turn("Merge it?", 1'000);
    CHECK(mark(*st, 1));
    CHECK(!facts.view("", 1).is_ok());

    // The server opens again: no marks, no views, a new run.
    CHECK(view("studio", 2));
    engine::AttentionFacts again(*st, nullptr, nullptr);
    CHECK(again.open(8).is_ok());
    std::uint64_t run = 0;
    CHECK(sync::decode_attention_number(st->get(sync::kKindServerRun, sync::kServerRunKey)->value, run) && run == 8);
    CHECK(!mark(*st, 1) && !mark(*st, 2) && viewed(*st, "studio") == 0);
    std::printf("attention unit: passed\n");
    return 0;
}
