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

    void poll(bool running) { CHECK(facts.session_polled(snap, id, running, now).is_ok()); }
    void say(Item::Kind kind, const std::string& text) {
        Item item;
        item.kind = kind;
        item.text = text;
        snap.transcript.push_back(std::move(item));
    }
    void turn(const std::string& reply, std::uint64_t ms) {
        ++snap.next_turn;
        snap.last_turn_errored = false;
        say(Item::Kind::UserPrompt, "go");
        poll(true);
        now += ms;
        say(Item::Kind::AiText, reply);
        poll(false);
    }
    void fail(const std::string& code) {
        ++snap.next_turn;
        poll(true);
        snap.last_turn_errored = true;
        snap.last_error_code = code;
        poll(false);
    }
};

}  // namespace

int main() {
    auto fs = store::make_mem_fs();
    store::OpenOptions opts;
    opts.create_if_missing = true;
    std::unique_ptr<store::Store> st;
    CHECK(store::Store::open(*fs, "/state", opts, st).is_ok());

    std::uint64_t now = 1'000'000;
    engine::AttentionFacts facts(*st, [] { return std::uint64_t{120'000}; });
    CHECK(facts.open(7).is_ok());
    Session ada{1, {}, facts, now};
    Session bo{2, {}, facts, now};

    // What a session came with is from before the server opened: no mark.
    ada.snap.last_turn_errored = true;
    ada.snap.last_error_code = "harness";
    ada.poll(false);
    bo.poll(false);
    ada.poll(false);
    CHECK(!mark(*st, 1) && !mark(*st, 2));

    // A short turn that asks nothing marks nothing; a question does, with its last line.
    bo.turn("Done.", 1'000);
    CHECK(!mark(*st, 2));
    bo.turn("I found two fixes.\nWhich one should I land?", 10'000);
    auto m = mark(*st, 2);
    CHECK(m && m->mark.reason == AttentionReason::Question && m->mark.text == "Which one should I land?");
    const auto first_seq = m->mark.seq;

    // A window views it: cleared for all, and the server says what that window views, and no other.
    CHECK(facts.view("studio", 2).is_ok());
    CHECK(!mark(*st, 2) && viewed(*st, "studio") == 2 && viewed(*st, "laptop") == 0);
    // While viewed nothing marks it.
    bo.turn("Shall I?", 1'000);
    CHECK(!mark(*st, 2));
    CHECK(facts.view("studio", 0).is_ok() && viewed(*st, "studio") == 0);

    // A long turn without a question.
    bo.turn("Done: all green.", 121'000);
    m = mark(*st, 2);
    CHECK(m && m->mark.reason == AttentionReason::Finished && m->mark.seq > first_seq);

    // An error marks with its code, for the script to word, and once: idle polls add nothing.
    ada.fail("harness");
    m = mark(*st, 1);
    CHECK(m && m->mark.reason == AttentionReason::Failed && m->code == "harness" && m->mark.text.empty());
    const auto version = st->get(sync::kKindAttention, "1")->version;
    ada.poll(false);
    ada.poll(false);
    CHECK(st->get(sync::kKindAttention, "1")->version == version);
    // The same error in the next turn is another.
    ada.fail("harness");
    CHECK(mark(*st, 1)->mark.seq > m->mark.seq);

    // A turn that opened and ended between two polls is still a turn.
    CHECK(facts.view("laptop", 1).is_ok() && facts.view("laptop", 0).is_ok());
    ++ada.snap.next_turn;
    ada.snap.last_turn_errored = false;
    ada.say(Item::Kind::UserPrompt, "go");
    ada.say(Item::Kind::AiText, "Ready?");
    ada.poll(false);
    CHECK(mark(*st, 1) && mark(*st, 1)->mark.reason == AttentionReason::Question);

    // Signed out is the sign-in card's to say: no mark.
    CHECK(facts.view("laptop", 1).is_ok() && facts.view("laptop", 0).is_ok());
    ada.snap.sign_in_held = true;
    ada.fail("no-credential");
    CHECK(!mark(*st, 1));
    ada.snap.sign_in_held = false;

    // A link that ends takes its windows' views with it, and the session is marked again.
    CHECK(facts.view("studio", 1).is_ok());
    CHECK(facts.link_ended().is_ok() && viewed(*st, "studio") == 0);
    ada.turn("Merge it?", 1'000);
    CHECK(mark(*st, 1));
    CHECK(!facts.view("", 1).is_ok());

    // The server opens again: no marks, no views, a new run.
    CHECK(facts.view("studio", 2).is_ok());
    engine::AttentionFacts again(*st, nullptr);
    CHECK(again.open(8).is_ok());
    std::uint64_t run = 0;
    CHECK(sync::decode_attention_number(st->get(sync::kKindServerRun, sync::kServerRunKey)->value, run) && run == 8);
    CHECK(!mark(*st, 1) && !mark(*st, 2) && viewed(*st, "studio") == 0);
    std::printf("attention unit: passed\n");
    return 0;
}
