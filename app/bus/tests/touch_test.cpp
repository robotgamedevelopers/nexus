// Swap row 3.1 (t-sp-bus-idle), part 4: an operation decodes no record it does not need and encodes only the
// records it changes. The bus keeps the state it last read or wrote, decoded, while the store's meta version says
// nothing else wrote since (BusEngine::DecodedCache); a store that cannot say so is read whole, as before.
//
// - One post with 10,000 notes present: no record read or decoded, one note and the meta written; a bus without the
//   kept state (a second engine on the same store) reads all 10,001.
// - A write from outside the bus (a new meta version) is seen at once: the next operation reads the store again.
// - The kept state is exactly what a fresh load decodes, after every step of a seeded run of mixed operations.
// - same_message, same_wake and same_board_note agree with the encoders on every byte of every field.
#include "bus.h"

#include <cstdio>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

int g_checks = 0;
int g_failed = 0;

void check(bool cond, const char* msg) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::fprintf(stderr, "CHECK FAILED: %s\n", msg);
    }
}

// Counts the records the bus reads (each one it then decodes) and the records it writes.
class CountingStore final : public StoreBackend {
public:
    MemoryStoreBackend inner;
    bool versioned = true;
    bool fail_next_commit = false;  // the next commit fails as a disk error would, writing nothing
    std::size_t records_read = 0;
    std::size_t records_written = 0;

    void reset() {
        records_read = 0;
        records_written = 0;
    }
    Status load(StoredState& out) override { return inner.load(out); }
    Status commit(std::uint64_t v, const StoredState& next) override { return inner.commit(v, next); }
    bool supports_keyed() const override { return true; }
    bool peek_keyed_version(std::uint64_t& out) const override { return versioned && inner.peek_keyed_version(out); }
    Status load_keyed(KeyedSnapshot& out) override {
        const Status s = inner.load_keyed(out);
        records_read += out.messages.size() + out.wakes.size() + out.board.size();
        return s;
    }
    Status commit_keyed(std::uint64_t v, const KeyedDelta& d) override {
        records_written += d.msg_puts.size() + d.wake_puts.size() + d.board_puts.size();
        return inner.commit_keyed(v, d);
    }
    Status commit_keyed_versioned(std::uint64_t v, const KeyedDelta& d, std::uint64_t& out) override {
        if (fail_next_commit) {
            fail_next_commit = false;
            out = 0;
            return Status::Refused("store_io", "injected disk error", "retry");
        }
        records_written += d.msg_puts.size() + d.wake_puts.size() + d.board_puts.size();
        return inner.commit_keyed_versioned(v, d, out);
    }
};

class Sink final : public WakeSink {
public:
    std::vector<WakeDeliveryRequest> taken;
    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        taken.push_back(req);
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::DispatchedPendingConfirm, {}, {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::StillPending;
    }
};

constexpr std::size_t kNotes = 10000;

void seed_notes(MemoryStoreBackend& store) {
    KeyedSnapshot snap;
    check(store.load_keyed(snap).ok && snap.has_meta, "seed: snapshot");
    KeyedDelta d;
    d.meta_bytes = snap.meta_bytes;
    for (std::size_t i = 0; i < kNotes; ++i) {
        BoardNote n;
        n.id = "nb-0000000000000009-" + std::to_string(i + 1);
        n.author_ai = "seed";
        n.posted_at_ms = 1'796'000'000'000ull + i;
        n.text = "note " + std::to_string(i);
        d.board_puts[n.id] = encode_board_note(n);
    }
    check(store.commit_keyed(snap.meta_version, d).ok, "seed: 10,000 notes written");
}

void test_one_post_with_10000_notes() {
    CountingStore store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    Sink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok && bus.add_ai("a").ok, "post: home");
    seed_notes(store.inner);

    store.reset();
    check(bus.board("a").find("more open notes not shown") != std::string::npos, "post: the board reads");
    std::printf("first read after an outside write: %zu records read\n", store.records_read);
    check(store.records_read == kNotes, "post: an outside write is read in full once");

    store.reset();
    BoardPostRequest req;
    req.author_ai = "a";
    req.text = "one more";
    const BoardPostReceipt rc = bus.board_post(req);
    check(rc.status.ok, "post: posted");
    std::printf("one post with %zu notes present: %zu records read, %zu written\n", kNotes, store.records_read,
                store.records_written);
    check(store.records_read == 0, "post: one post decodes no note");
    check(store.records_written == 1, "post: one post writes one note (and the meta)");

    store.reset();
    const std::string all = bus.board("a", true);
    check(store.records_read == 0, "post: board all decodes nothing again");
    check(all.find(rc.id) != std::string::npos && all.find("note 0") != std::string::npos &&
              all.find("note 9999") != std::string::npos,
          "post: board all lists every note, as v1's does");

    // A bus without the kept state pays the old price: every record, for one post.
    BusEngine cold(store, clock, scanner, sink);
    store.versioned = false;
    store.reset();
    req.text = "from a cold bus";
    check(cold.board_post(req).status.ok, "post: cold post");
    std::printf("one post from a bus that keeps nothing: %zu records read\n", store.records_read);
    check(store.records_read == kNotes + 1, "post: without the kept state, every note is read");
    store.versioned = true;

    // The warm bus sees the cold one's write (a new meta version) at once.
    store.reset();
    check(bus.board("a", true).find("from a cold bus") != std::string::npos, "post: an outside write is seen");
    check(store.records_read == kNotes + 2, "post: and read in full once");
}

// A commit that fails drops the kept state: the next operation reads the store whole, and finds only what was
// written. Both a CAS conflict (another writer won) and a disk error.
void test_failed_commit_drops_kept_state() {
    CountingStore store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    Sink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok && bus.add_ai("a").ok, "failed: home");
    BoardPostRequest req;
    req.author_ai = "a";
    req.text = "kept";
    check(bus.board_post(req).status.ok, "failed: a first post (the bus now keeps its state)");
    store.reset();
    req.text = "warm";
    check(bus.board_post(req).status.ok && store.records_read == 0, "failed: a warm post reads nothing");

    // A conflict: the first commit is refused; the retry must not trust what it kept.
    store.inner.inject_conflict_once();
    store.reset();
    req.text = "after a conflict";
    check(bus.board_post(req).status.ok, "failed: the post succeeds on its retry");
    check(store.records_read == 2, "failed: a conflict drops the kept state (the retry reads the store whole)");
    store.reset();
    check(bus.board("a", true).find("after a conflict") != std::string::npos && store.records_read == 0,
          "failed: the retry's own commit is kept again");

    // A disk error: the post fails, nothing is written, and nothing the failed post built is kept.
    store.fail_next_commit = true;
    req.text = "never written";
    check(!bus.board_post(req).status.ok, "failed: a disk error fails the post");
    store.reset();
    const std::string all = bus.board("a", true);
    check(store.records_read == 3, "failed: after a disk error the next read reads the store whole");
    check(all.find("never written") == std::string::npos && all.find("after a conflict") != std::string::npos,
          "failed: the board holds what was written and not the failed post");
}

// Records set aside (#2193) are moved and revived from the store's snapshot, so the bus never keeps a decoded state
// while any is aside or any quarantine copy or owed notice is stored: each operation reads the store whole, and the
// set-aside bytes are never touched. A revival is a change (it commits), and once nothing is aside the bus keeps its
// state again.
void test_set_aside_records_are_never_kept() {
    {
        CountingStore store;
        ManualClock clock;
        BuiltinSecretScanner scanner;
        Sink sink;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok && bus.add_ai("a").ok, "aside: home");
        BoardPostRequest req;
        req.author_ai = "a";
        req.text = "one";
        check(bus.board_post(req).status.ok, "aside: first post");
        KeyedSnapshot snap;
        check(store.inner.load_keyed(snap).ok, "aside: snapshot");
        KeyedDelta aside;
        aside.meta_bytes = snap.meta_bytes;
        aside.quarantine_puts["board/nb-0000000000000009-1"] = "not a bus record";
        aside.aside_owed_puts["board/nb-0000000000000009-1"] = "corrupt";
        check(store.inner.commit_keyed(snap.meta_version, aside).ok, "aside: a record is set aside");
        for (const char* text : {"two", "three", "four"}) {
            store.reset();
            req.text = text;
            check(bus.board_post(req).status.ok, "aside: a post while a record is aside");
            check(store.records_read > 0, "aside: no kept state while a record is aside (the store is read whole)");
        }
        KeyedSnapshot after;
        check(store.inner.load_keyed(after).ok, "aside: snapshot after");
        check(after.quarantine.count("board/nb-0000000000000009-1") == 1 &&
                  after.quarantine.at("board/nb-0000000000000009-1") == "not a bus record",
              "aside: the set-aside bytes are untouched");
        check(after.aside_owed.count("board/nb-0000000000000009-1") == 1, "aside: its owed notice stays until told");
        check(after.board.size() == 4, "aside: every post landed");
    }
    {
        CountingStore store;
        ManualClock clock;
        BuiltinSecretScanner scanner;
        Sink sink;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok && bus.add_ai("a").ok, "revive: home");
        BoardNote n;
        n.id = "nb-0000000000000009-77";
        n.author_ai = "seed";
        n.posted_at_ms = clock.now_ms();
        n.text = "came back";
        KeyedSnapshot snap;
        check(store.inner.load_keyed(snap).ok, "revive: snapshot");
        KeyedDelta aside;
        aside.meta_bytes = snap.meta_bytes;
        aside.quarantine_puts["board/" + n.id] = encode_board_note(n);
        aside.aside_owed_puts["board/" + n.id] = "newer";
        check(store.inner.commit_keyed(snap.meta_version, aside).ok, "revive: a readable record waits aside");
        (void)bus.tick();
        KeyedSnapshot after;
        check(store.inner.load_keyed(after).ok, "revive: snapshot after the tick");
        check(after.board.count(n.id) == 1 && after.quarantine.empty() && after.aside_owed.empty(),
              "revive: a revival commits: the note is live, its copy and owed notice gone");
        BoardPostRequest req;
        req.author_ai = "a";
        req.text = "after";
        store.reset();
        check(bus.board_post(req).status.ok && store.records_read == 1, "revive: the next post reads the store once");
        store.reset();
        req.text = "kept again";
        check(bus.board_post(req).status.ok && store.records_read == 0,
              "revive: with nothing aside the bus keeps its state again");
    }
}

bool same_state(const BusState& a, const BusState& b) {
    if (encode_meta(a) != encode_meta(b)) return false;
    if (a.messages.size() != b.messages.size() || a.wakes.size() != b.wakes.size() || a.board.size() != b.board.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.messages.size(); ++i) {
        if (!same_message(a.messages[i], b.messages[i])) return false;
    }
    for (std::size_t i = 0; i < a.wakes.size(); ++i) {
        if (!same_wake(a.wakes[i], b.wakes[i])) return false;
    }
    for (std::size_t i = 0; i < a.board.size(); ++i) {
        if (!same_board_note(a.board[i], b.board[i])) return false;
    }
    return true;
}

// After every step of a seeded run, the state the bus keeps equals what a fresh bus decodes from the store.
void test_kept_state_is_a_fresh_load() {
    CountingStore store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    Sink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "kept: home");
    check(bus.add_ai("a").ok && bus.add_ai("b").ok, "kept: AIs");
    std::vector<std::uint64_t> sessions(4, 0);
    for (std::size_t i = 0; i < sessions.size(); ++i) {
        check(bus.open_session(i < 2 ? "a" : "b", sessions[i], {}, "local", true).ok, "kept: session");
    }
    std::mt19937 rng(7);
    std::vector<std::string> notes;
    std::size_t mismatches = 0;
    for (int step = 0; step < 400; ++step) {
        const unsigned op = rng() % 10;
        const std::uint64_t s = sessions[rng() % sessions.size()];
        const std::string ai = s <= sessions[1] ? "a" : "b";
        if (op < 3) {
            SendRequest req;
            req.from_session = s;
            req.to = ai == "a" ? "b" : "a";
            req.subject = "s" + std::to_string(step);
            req.body = "b";
            (void)bus.send(req);
        } else if (op == 3) {
            (void)bus.dispatch_all();
        } else if (op == 4 && !sink.taken.empty()) {
            const auto t = sink.taken[rng() % sink.taken.size()];
            (void)bus.confirm_vendor_turn(t.session_id, t.expected_attempt, "vt");
        } else if (op == 5) {
            BoardPostRequest req;
            req.author_ai = ai;
            req.text = "n" + std::to_string(step);
            const BoardPostReceipt rc = bus.board_post(req);
            if (rc.status.ok) notes.push_back(rc.id);
        } else if (op == 6 && !notes.empty()) {
            (void)bus.board_take(ai, notes[rng() % notes.size()]);
        } else if (op == 7) {
            ScheduleRequest req;
            req.from_session = s;
            req.author_ai = ai;
            req.to = ai;
            req.subject = "w";
            req.body = "w";
            req.in = "5m";
            if (rng() % 2) {
                req.in.clear();
                req.every = "5m";
                req.key = "k" + std::to_string(rng() % 3);
            }
            (void)bus.schedule(req);
        } else if (op == 8) {
            clock.advance(5 * 60000);
            (void)bus.tick();
        } else {
            (void)bus.set_duty(ai, rng() % 3 == 0 ? Duty::Off : Duty::On, {}, {}, s);
        }
        BusEngine fresh(store.inner, clock, scanner, sink);
        if (!same_state(bus.snapshot(), fresh.snapshot())) ++mismatches;
    }
    check(mismatches == 0, "kept: the kept state is a fresh load after every step");
}

// Flipping any byte of a record's encoding that still decodes to a different encoding must make the record differ.
template <typename Rec, typename Encode, typename Decode, typename Same>
std::size_t flip_disagreements(const Rec& rec, Encode encode, Decode decode, Same same) {
    const std::string bytes = encode(rec);
    Rec back;
    std::size_t bad = (decode(bytes, back).ok && same(rec, back)) ? 0 : 1;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        std::string flipped = bytes;
        flipped[i] = static_cast<char>(flipped[i] ^ 0x01);
        Rec other;
        if (!decode(flipped, other).ok) continue;
        if (encode(other) != bytes && same(rec, other)) ++bad;
    }
    return bad;
}

void test_same_record_matches_the_encoders() {
    BusMessage m;
    m.seq = 11; m.id = "nx-1-ab"; m.upstream_id = "up"; m.sent_at_ms = 12; m.given_at_ms = 13;
    m.delivered_at_ms = 14; m.moved_at_ms = 15; m.from_server = "srv"; m.from_ai = "fa"; m.from_address = "fad";
    m.from_session = 16; m.to_address = "tad"; m.to_ai = "ta"; m.to_session = 17; m.origin_session = 18;
    m.moved_to = 19; m.reply_to = "rt"; m.subject = "su"; m.body = "bo"; m.prompt = "pr"; m.attempt = 20;
    m.turn = 21; m.vendor_turn = "vt"; m.stage = MessageStage::Unknown; m.hold_reason = "hr"; m.wake_error = "we";
    m.from_timer = true; m.own_moved = true; m.stuck_told = true; m.unknown_told_to_ai = true;
    check(flip_disagreements(m, encode_message, decode_message, same_message) == 0,
          "same_message: every encoded field is compared");
    BusMessage waiting;
    waiting.id = "nx-1-cd";
    waiting.stage = MessageStage::Held;
    waiting.hold_reason = "held, no session";
    BusMessage replay = waiting;
    replay.given_again = true;
    check(!same_message(waiting, replay), "the replay mark changes the stored message");
    BusMessage read;
    check(decode_message(encode_message(replay), read).ok && same_message(replay, read) &&
              read.vendor_turn.empty() && read.hold_reason == waiting.hold_reason,
          "replay round trip restores the mark without changing user-visible status fields");
    BusMessage legacy_shape = waiting;
    legacy_shape.vendor_turn = std::string(1, '\0') + "nexus-cut-mail";
    check(encode_message(replay) == encode_message(legacy_shape), "the replay mark uses the existing record shape");
    ScheduledWake w;
    w.id = "nw-1-2"; w.author_ai = "au"; w.to_raw = "tr"; w.target_identity = "ti"; w.target_ai = "tai";
    w.target_is_bare_ai = true; w.author_session = 3; w.posted_at_ms = 4; w.due_at_ms = 5; w.start_at_ms = 6;
    w.every_ms = 7; w.subject = "su"; w.body = "bo"; w.key = "ke";
    check(flip_disagreements(w, encode_wake, decode_wake, same_wake) == 0, "same_wake: every encoded field is compared");
    BoardNote n;
    n.id = "nb-1-2"; n.author_ai = "au"; n.to_ai = "to"; n.posted_at_ms = 3; n.text = "tx"; n.taken_by = "tb";
    n.taken_at_ms = 4;
    n.files.push_back(NoteAttachment{"na", "ci", 5, "sh"});
    check(flip_disagreements(n, encode_board_note, decode_board_note, same_board_note) == 0,
          "same_board_note: every encoded field is compared");
}

} // namespace

int main() {
    test_same_record_matches_the_encoders();
    test_one_post_with_10000_notes();
    test_kept_state_is_a_fresh_load();
    test_failed_commit_drops_kept_state();
    test_set_aside_records_are_never_kept();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
