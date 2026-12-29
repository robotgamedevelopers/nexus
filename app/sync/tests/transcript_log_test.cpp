// Row 3.7: a transcript is appended to, not rewritten and sent again whole on every change.
// Unit tests over the real Store (MemFs), publish_session_projection, TranscriptLog, ServerSync and
// WindowSync on an in-memory channel pair. No real time, no sockets.
#include "transcript_log.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

namespace {

std::atomic<int> g_checks{0};

void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(expr)                                        \
    do {                                                   \
        g_checks.fetch_add(1, std::memory_order_relaxed);  \
        if (!(expr)) fail_at(#expr, __LINE__);             \
    } while (false)

using Kind = sync_ns::SyncedTranscriptKind;
using View = sync_ns::TranscriptView;
using Entry = sync_ns::SyncedTranscriptEntry;

std::unique_ptr<store_ns::Store> open_store(store_ns::MemFs& fs, const char* dir) {
    std::unique_ptr<store_ns::Store> store;
    store_ns::OpenOptions opts;
    opts.auto_compact_bytes = 0;
    CHECK(store_ns::Store::open(fs, dir, opts, store).is_ok());
    return store;
}

Entry make(std::uint64_t turn, Kind kind, std::string text, bool peer = false) {
    Entry e;
    e.turn_id = turn;
    e.kind = kind;
    e.sealed = true;
    e.text = std::move(text);
    e.peer = peer;
    return e;
}

sync_ns::SessionProjectionInput input_of(std::uint64_t sid, std::vector<Entry> entries) {
    sync_ns::SessionProjectionInput in;
    in.session_id = sid;
    in.driver_alive = true;
    in.transcript_entries = std::move(entries);
    return in;
}

// The events of the store's last transaction.
std::vector<store_ns::WatchEvent> last_tx(const store_ns::Store& store) {
    std::vector<store_ns::WatchEvent> evs;
    CHECK(store.poll_watches(store.seq() - 1, evs).is_ok());
    return evs;
}

std::size_t count_kind(const std::vector<store_ns::WatchEvent>& evs, const char* kind, store_ns::HistoryOp op) {
    std::size_t n = 0;
    for (const auto& ev : evs) n += (ev.kind == kind && ev.op == op) ? 1u : 0u;
    return n;
}

bool same_entries(const std::vector<Entry>& a, const std::vector<Entry>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].entry_seq != b[i].entry_seq || a[i].turn_id != b[i].turn_id || a[i].kind != b[i].kind ||
            a[i].sealed != b[i].sealed || a[i].continues != b[i].continues || a[i].peer != b[i].peer ||
            a[i].answer != b[i].answer || a[i].compaction != b[i].compaction ||
            a[i].detail_start != b[i].detail_start || a[i].account_email_end != b[i].account_email_end ||
            a[i].text != b[i].text) {
            return false;
        }
    }
    return true;
}

// What the whole record before this layout would hold for an input: entries 1..N sealed, then the
// growing reply.
std::vector<Entry> whole_of(const sync_ns::SessionProjectionInput& in) {
    std::vector<Entry> out;
    std::uint64_t seq = 1;
    for (auto e : in.transcript_entries) {
        e.entry_seq = seq++;
        e.sealed = true;
        out.push_back(std::move(e));
    }
    if (!in.growing_text.empty()) {
        Entry g;
        g.entry_seq = seq;
        g.turn_id = in.open_turn_id;
        g.kind = Kind::Ai;
        g.sealed = false;
        g.continues = in.growing_continuing;
        g.text = in.growing_text;
        g.peer = in.growing_peer;
        out.push_back(std::move(g));
    }
    return out;
}

class CountingTransport final : public sync_ns::ChannelTransport {
public:
    explicit CountingTransport(sync_ns::ChannelTransport& inner) : inner_(inner) {}
    std::uint64_t state_bytes = 0;
    sync_ns::Status send(const std::string& ch, const void* data, std::size_t size) override {
        if (ch == sync_ns::kChannelState) state_bytes += size;
        return inner_.send(ch, data, size);
    }
    sync_ns::Status receive(const std::string& ch, void* data, std::size_t cap, std::size_t& got) override {
        return inner_.receive(ch, data, cap, got);
    }
    std::uint64_t connection_id() const override { return inner_.connection_id(); }
    void drop_link(const std::string& why) override { inner_.drop_link(why); }

private:
    sync_ns::ChannelTransport& inner_;
};

void pump(sync_ns::ServerSync& srv, sync_ns::WindowSync& win, int rounds = 8) {
    for (int i = 0; i < rounds; ++i) {
        CHECK(win.tick().is_ok());
        CHECK(srv.tick().is_ok());
        CHECK(win.tick().is_ok());
    }
}

// ---- the store layout ----

void test_append_writes_one_entry_and_the_head() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "append");
    sync_ns::TranscriptLog log;
    std::vector<Entry> entries;
    for (int i = 0; i < 10; ++i) {
        entries.push_back(make(static_cast<std::uint64_t>(i / 2 + 1), i % 2 ? Kind::Ai : Kind::Person,
                               "line " + std::to_string(i)));
    }
    auto in = input_of(7, entries);
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    CHECK(store->list(sync_ns::kKindSessionTranscriptEntry, sync_ns::transcript_entry_prefix(7)).size() == 10);

    // One line added: one entry record and the head, nothing rewritten.
    in.transcript_entries.push_back(make(6, Kind::Person, "line 10"));
    bool changed = false;
    CHECK(sync_ns::publish_session_projection(*store, in, &changed, &log).is_ok());
    CHECK(changed);
    auto evs = last_tx(*store);
    CHECK(count_kind(evs, sync_ns::kKindSessionTranscriptEntry, store_ns::HistoryOp::Put) == 1);
    CHECK(count_kind(evs, sync_ns::kKindSessionTranscriptEntry, store_ns::HistoryOp::Erase) == 0);
    CHECK(count_kind(evs, sync_ns::kKindSessionTranscript, store_ns::HistoryOp::Put) == 1);
    for (const auto& ev : evs) {
        if (ev.kind == sync_ns::kKindSessionTranscriptEntry) CHECK(ev.key == sync_ns::transcript_entry_key(7, 11));
    }

    // A growing reply: each token writes one piece, of that token alone, and the head.
    in.open_turn_id = 7;
    in.growing_text = "The rep";
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    in.growing_text += "ly";
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    evs = last_tx(*store);
    CHECK(count_kind(evs, sync_ns::kKindSessionTranscriptEntry, store_ns::HistoryOp::Put) == 0);
    CHECK(count_kind(evs, sync_ns::kKindSessionTranscript, store_ns::HistoryOp::Put) == 1);
    const auto head_rec = store->get(sync_ns::kKindSessionTranscript, "7");
    CHECK(head_rec.has_value());
    sync_ns::TranscriptHead head;
    CHECK(sync_ns::decode_transcript_head(head_rec->value, head));
    CHECK(head.sealed_count == 11 && head.tail.size() == 1 && head.tail[0].entry_seq == 12);
    CHECK(head.tail[0].text.empty() && !head.tail[0].sealed);
    CHECK(head.growth_pieces == 2 && head.growth_bytes == 9);
    CHECK(count_kind(evs, sync_ns::kKindSessionTranscriptGrowth, store_ns::HistoryOp::Put) == 1);
    for (const auto& ev : evs) {
        std::uint64_t sid = 0;
        bool peer = true;
        std::string text;
        if (ev.kind == sync_ns::kKindSessionTranscriptGrowth)
            CHECK(sync_ns::decode_transcript_growth(ev.value, sid, peer, text) && sid == 7 && !peer && text == "ly");
    }
    CHECK(head_rec->value.size() < 128);

    // Unchanged: nothing is written.
    const auto seq = store->seq();
    changed = true;
    CHECK(sync_ns::publish_session_projection(*store, in, &changed, &log).is_ok());
    CHECK(!changed && store->seq() == seq);

    // The store reads back exactly the whole transcript the old record held.
    std::uint64_t open = 0;
    std::vector<Entry> got;
    CHECK(sync_ns::read_session_transcript(*store, 7, open, got));
    CHECK(open == 7 && same_entries(got, whole_of(in)));
}

void test_earlier_change_rewrites_that_position_only() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "edit");
    sync_ns::TranscriptLog log;
    auto in = input_of(3, {make(1, Kind::Person, "p1"), make(1, Kind::Ai, "a1"), make(2, Kind::Person, "p2"),
                           make(2, Kind::Ai, "a2"), make(3, Kind::Person, "p3")});
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());

    // A redaction finishing an earlier reply changes that entry alone.
    in.transcript_entries[1].text += " <REDACTED>";
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    auto evs = last_tx(*store);
    CHECK(count_kind(evs, sync_ns::kKindSessionTranscriptEntry, store_ns::HistoryOp::Put) == 1);
    for (const auto& ev : evs) {
        if (ev.kind == sync_ns::kKindSessionTranscriptEntry) CHECK(ev.key == sync_ns::transcript_entry_key(3, 2));
    }

    // A notice put in before the last entry rewrites from there on (two positions).
    in.transcript_entries.insert(in.transcript_entries.begin() + 4, make(2, Kind::CommandNotice, "/usage"));
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    evs = last_tx(*store);
    CHECK(count_kind(evs, sync_ns::kKindSessionTranscriptEntry, store_ns::HistoryOp::Put) == 2);

    // A shorter transcript (a rolled-back turn) erases the positions past its end.
    in.transcript_entries.resize(3);
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    evs = last_tx(*store);
    CHECK(count_kind(evs, sync_ns::kKindSessionTranscriptEntry, store_ns::HistoryOp::Erase) == 3);
    CHECK(count_kind(evs, sync_ns::kKindSessionTranscriptEntry, store_ns::HistoryOp::Put) == 0);
    CHECK(store->list(sync_ns::kKindSessionTranscriptEntry, sync_ns::transcript_entry_prefix(3)).size() == 3);

    std::uint64_t open = 0;
    std::vector<Entry> got;
    CHECK(sync_ns::read_session_transcript(*store, 3, open, got));
    CHECK(same_entries(got, whole_of(in)));
}

void test_session_keys_do_not_overlap() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "keys");
    sync_ns::TranscriptLog log;
    CHECK(sync_ns::publish_session_projection(*store, input_of(1, {make(1, Kind::Person, "one")}), nullptr, &log)
              .is_ok());
    CHECK(sync_ns::publish_session_projection(*store, input_of(12, {make(1, Kind::Person, "twelve")}), nullptr,
                                              &log).is_ok());
    CHECK(sync_ns::transcript_entry_key(1, 0x1f) == "1/000000000000001f");
    CHECK(sync_ns::transcript_entry_key(1, 9) < sync_ns::transcript_entry_key(1, 10));
    std::uint64_t open = 0;
    std::vector<Entry> got;
    CHECK(sync_ns::read_session_transcript(*store, 1, open, got));
    CHECK(got.size() == 1 && got[0].text == "one");
    CHECK(sync_ns::read_session_transcript(*store, 12, open, got));
    CHECK(got.size() == 1 && got[0].text == "twelve");
}

// A store written before this layout holds the whole transcript in the head (format 1). It reads as
// it is, and the first publish rewrites it in this layout in one transaction, losing nothing.
void test_legacy_whole_record_is_read_and_rewritten() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "legacy");
    std::vector<Entry> old = {make(1, Kind::Person, "before"), make(1, Kind::Ai, "the layout")};
    old[0].entry_seq = 1;
    old[1].entry_seq = 2;
    CHECK(store->transact([&](store_ns::Transaction& tx) {
        return tx.put(sync_ns::kKindSessionTranscript, "5", sync_ns::encode_synced_transcript(5, 0, old));
    }).is_ok());
    std::uint64_t open = 9;
    std::vector<Entry> got;
    CHECK(sync_ns::read_session_transcript(*store, 5, open, got));
    CHECK(open == 0 && same_entries(got, old));

    sync_ns::TranscriptLog log;
    auto in = input_of(5, {make(1, Kind::Person, "before"), make(1, Kind::Ai, "the layout"),
                           make(2, Kind::Person, "after")});
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    const auto evs = last_tx(*store);
    CHECK(count_kind(evs, sync_ns::kKindSessionTranscriptEntry, store_ns::HistoryOp::Put) == 3);
    const auto head = store->get(sync_ns::kKindSessionTranscript, "5");
    CHECK(head && sync_ns::transcript_head_format(head->value) == sync_ns::kTranscriptHeadFormat);
    CHECK(sync_ns::read_session_transcript(*store, 5, open, got));
    CHECK(same_entries(got, whole_of(in)));

    // A stray entry record with no head (a store cut mid-way by hand) is erased on the next publish.
    CHECK(store->transact([&](store_ns::Transaction& tx) {
        Entry stray = make(1, Kind::Ai, "stray");
        stray.entry_seq = 4;
        return tx.put(sync_ns::kKindSessionTranscriptEntry, sync_ns::transcript_entry_key(6, 4),
                      sync_ns::encode_transcript_entry(6, stray, false));
    }).is_ok());
    CHECK(sync_ns::publish_session_projection(*store, input_of(6, {make(1, Kind::Person, "fresh")}), nullptr, &log)
              .is_ok());
    CHECK(store->list(sync_ns::kKindSessionTranscriptEntry, sync_ns::transcript_entry_prefix(6)).size() == 1);
    CHECK(sync_ns::read_session_transcript(*store, 6, open, got));
    CHECK(got.size() == 1 && got[0].text == "fresh");
}

// The log's memory is never trusted past the store: a failed commit and another writer both make
// the next publish read the store again, so it still writes what is missing.
void test_log_memory_follows_the_store() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "memory");
    sync_ns::TranscriptLog log;
    auto in = input_of(4, {make(1, Kind::Person, "p1"), make(1, Kind::Ai, "a1")});
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());

    in.transcript_entries.push_back(make(2, Kind::Person, std::string(4096, 'x')));
    store->set_max_payload_for_test(256);
    CHECK(!sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    store->set_max_payload_for_test(0x7FFFFFFFu);
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    std::uint64_t open = 0;
    std::vector<Entry> got;
    CHECK(sync_ns::read_session_transcript(*store, 4, open, got));
    CHECK(same_entries(got, whole_of(in)));

    // Another writer erases entry 2 and writes the head again (same bytes, a new record version).
    const auto head = store->get(sync_ns::kKindSessionTranscript, "4");
    CHECK(store->transact([&](store_ns::Transaction& tx) {
        const auto e = tx.erase(sync_ns::kKindSessionTranscriptEntry, sync_ns::transcript_entry_key(4, 2));
        return e.is_ok() ? tx.put(sync_ns::kKindSessionTranscript, "4", head->value) : e;
    }).is_ok());
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    CHECK(sync_ns::read_session_transcript(*store, 4, open, got));
    CHECK(same_entries(got, whole_of(in)));
}

// A head written between the plan and its commit (another writer, or another publish of the same
// session) fails the commit instead of being overwritten by a plan made against older records; the
// next publish reads the store again and writes what is missing.
void test_head_written_between_plan_and_commit() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "race");
    sync_ns::TranscriptLog log;
    auto in = input_of(9, {make(1, Kind::Person, "p1"), make(1, Kind::Ai, "a1")});
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());

    in.transcript_entries.push_back(make(2, Kind::Person, "p2"));
    sync_ns::TranscriptWrites writes;
    CHECK(log.plan(*store, 9, 0, in.transcript_entries, {}, writes).is_ok());
    CHECK(writes.puts.size() == 1 && writes.expected_head_version != 0);

    // Meanwhile another writer publishes a longer transcript (a reply after p2), and its head.
    auto other = in;
    other.transcript_entries.push_back(make(2, Kind::Ai, "a2"));
    sync_ns::TranscriptLog other_log;
    CHECK(sync_ns::publish_session_projection(*store, other, nullptr, &other_log).is_ok());
    const auto seq = store->seq();
    const auto st = store->transact([&](store_ns::Transaction& tx) {
        return sync_ns::TranscriptLog::stage(tx, 9, writes);
    });
    CHECK(st.code() == store_ns::Status::Code::Conflict);
    CHECK(store->seq() == seq);
    log.settle(*store, 9, false);

    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    std::uint64_t open = 0;
    std::vector<Entry> got;
    CHECK(sync_ns::read_session_transcript(*store, 9, open, got));
    CHECK(same_entries(got, whole_of(in)));
}

void test_records_refuse_what_they_do_not_hold() {
    Entry e = make(3, Kind::Ai, "sealed");
    e.entry_seq = 2;
    auto rec = sync_ns::encode_transcript_entry(9, e, true);
    std::uint64_t sid = 0;
    Entry out;
    bool fold = false;
    CHECK(sync_ns::decode_transcript_entry(rec, sid, out, &fold) && sid == 9 && fold && out.entry_seq == 2);
    auto extra = rec;
    extra.push_back(0);
    CHECK(!sync_ns::decode_transcript_entry(extra, sid, out));
    auto unsealed = sync_ns::encode_transcript_entry(9, [&] { Entry u = e; u.sealed = false; return u; }(), false);
    CHECK(!sync_ns::decode_transcript_entry(unsealed, sid, out));
    sync_ns::TranscriptHead head;
    head.session_id = 9;
    head.sealed_count = 1;
    head.reply_from = 2;
    head.reply_to = 1;  // a range past its own end
    sync_ns::TranscriptHead back;
    CHECK(!sync_ns::decode_transcript_head(sync_ns::encode_transcript_head(head), back));
    head.reply_from = head.reply_to = 1;
    CHECK(sync_ns::decode_transcript_head(sync_ns::encode_transcript_head(head), back) && back == head);
}

// ---- sync ----

struct Window {
    sync_ns::MemoryChannelPair pair;
    CountingTransport link{pair.server_side()};
    std::unique_ptr<sync_ns::ServerSync> srv;
    std::unique_ptr<sync_ns::WindowSync> win;
    Window(store_ns::Store& store, View view, std::string text_session = {}) {
        sync_ns::ServerOptions so;
        so.text_session = std::move(text_session);
        srv = std::make_unique<sync_ns::ServerSync>(store, link, so);
        CHECK(srv->start().is_ok());
        sync_ns::WindowOptions wo;
        wo.view = view;
        win = std::make_unique<sync_ns::WindowSync>(pair.window_side(), wo);
    }
    void pump(int rounds = 8) { ::pump(*srv, *win, rounds); }
};

// One line added to a long transcript sends the window one entry and the head, never the history;
// a window that was away catches up from its position, with no snapshot.
void test_window_gets_the_change_and_resumes_from_its_position() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "wire");
    sync_ns::TranscriptLog log;
    std::vector<Entry> entries;
    for (int i = 0; i < 1000; ++i) {
        entries.push_back(make(static_cast<std::uint64_t>(i / 2 + 1), i % 2 ? Kind::Ai : Kind::Person,
                               "history line " + std::to_string(i)));
    }
    auto in = input_of(2, entries);
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    Window w(*store, View::Full);
    w.pump();
    CHECK(w.win->ready() && w.srv->snapshots_sent() == 1);
    const auto connected = w.link.state_bytes;
    CHECK(connected > 1000u * 14u);

    const auto before = w.link.state_bytes;
    in.transcript_entries.push_back(make(501, Kind::Person, "one more line"));
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    w.pump();
    CHECK(w.link.state_bytes - before < 512u);
    std::uint64_t open = 0;
    std::vector<Entry> got;
    CHECK(sync_ns::read_replicated_session_transcript(*w.win, 2, open, got));
    CHECK(same_entries(got, whole_of(in)));

    // Away while two lines and a growing reply arrive; back, it is sent those and nothing else.
    w.pair.set_outage(true);
    in.transcript_entries.push_back(make(501, Kind::Ai, "answer"));
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    in.transcript_entries.push_back(make(502, Kind::Person, "next"));
    in.open_turn_id = 502;
    in.growing_text = "partial";
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    w.pair.drop_channel_queues(sync_ns::kChannelState);
    w.pair.set_outage(false);
    w.win->on_link_reconnected();
    const auto back = w.link.state_bytes;
    w.pump();
    CHECK(w.srv->snapshots_sent() == 1);
    CHECK(w.link.state_bytes - back < 1024u);
    CHECK(sync_ns::read_replicated_session_transcript(*w.win, 2, open, got));
    CHECK(open == 502 && same_entries(got, whole_of(in)));

    // A window that connects late gets everything once, as a snapshot.
    Window late(*store, View::Full);
    late.pump();
    CHECK(sync_ns::read_replicated_session_transcript(*late.win, 2, open, got));
    CHECK(same_entries(got, whole_of(in)));
}

// The record-level views give every window exactly what the whole-record projection gave it before
// this layout: the same store contents in format 1, synced to a window with the same view, is the
// oracle. Random transcripts with other AIs' turns, questions, notices, edits and shrinks.
void test_views_match_the_whole_record_projection() {
    const View views[] = {View::Full, View::HideBus, View::FoldPeers};
    for (std::uint32_t seed = 1; seed <= 40; ++seed) {
        std::mt19937 rng(seed);
        auto below = [&](unsigned n) { return static_cast<unsigned>(rng() % n); };
        store_ns::MemFs fs_new, fs_old;
        auto fresh = open_store(fs_new, "views-new");
        auto legacy = open_store(fs_old, "views-old");
        sync_ns::TranscriptLog log;
        std::vector<std::unique_ptr<Window>> now, was;
        for (const View v : views) {
            now.push_back(std::make_unique<Window>(*fresh, v));
            was.push_back(std::make_unique<Window>(*legacy, v));
        }
        now.push_back(std::make_unique<Window>(*fresh, View::Full, "8"));
        was.push_back(std::make_unique<Window>(*legacy, View::Full, "8"));

        sync_ns::SessionProjectionInput in = input_of(8, {});
        std::uint64_t turn = 1;
        for (int step = 0; step < 30; ++step) {
            const unsigned op = below(10);
            const bool peer = below(3) == 0;
            if (op < 4) {
                const Kind k = below(2) ? Kind::Ai : (below(4) ? Kind::Person : Kind::CommandNotice);
                if (k == Kind::Person && below(2)) ++turn;
                in.transcript_entries.push_back(make(turn, k, below(2) ? "is it done?" : "it is done.", peer));
            } else if (op < 6) {
                in.open_turn_id = below(2) ? turn : 0;
                in.growing_text = in.open_turn_id ? std::string(1 + below(3), 'g') : std::string();
                in.growing_peer = peer;
            } else if (op < 7 && !in.transcript_entries.empty()) {
                auto& e = in.transcript_entries[below(static_cast<unsigned>(in.transcript_entries.size()))];
                e.text = below(2) ? e.text + "?" : "edited.";
            } else if (op < 8 && !in.transcript_entries.empty()) {
                in.transcript_entries.resize(below(static_cast<unsigned>(in.transcript_entries.size())));
            } else if (op < 9 && !in.transcript_entries.empty()) {
                in.transcript_entries.insert(in.transcript_entries.begin() +
                                                 below(static_cast<unsigned>(in.transcript_entries.size())),
                                             make(turn, Kind::CommandNotice, "notice", peer));
            } else {
                ++turn;
            }
            CHECK(sync_ns::publish_session_projection(*fresh, in, nullptr, &log).is_ok());
            const auto whole = whole_of(in);
            CHECK(legacy->transact([&](store_ns::Transaction& tx) {
                return tx.put(sync_ns::kKindSessionTranscript, "8",
                              sync_ns::encode_synced_transcript(8, in.open_turn_id, whole));
            }).is_ok());
            if (below(4) == 0) continue;  // let some changes pile up before the windows look
            for (std::size_t i = 0; i < now.size(); ++i) {
                now[i]->pump();
                was[i]->pump();
                std::uint64_t open_now = 0, open_was = 0;
                std::vector<Entry> got_now, got_was;
                CHECK(sync_ns::read_replicated_session_transcript(*now[i]->win, 8, open_now, got_now));
                CHECK(sync_ns::read_replicated_session_transcript(*was[i]->win, 8, open_was, got_was));
                CHECK(open_now == open_was);
                if (!same_entries(got_now, got_was)) {
                    std::fprintf(stderr, "seed %u step %d window %zu: %zu entries, whole record %zu\n", seed, step, i,
                                 got_now.size(), got_was.size());
                }
                CHECK(same_entries(got_now, got_was));
            }
        }
    }
}

// A window that changes view gets other entry records under the same transcript: its head says
// which view it was projected for, so a window that compares heads (WindowShell) sees the change.
void test_view_change_moves_the_head() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "view-change");
    sync_ns::TranscriptLog log;
    const auto in = input_of(4, {make(1, Kind::Person, "the person asks"), make(1, Kind::Ai, "an answer"),
                                 make(2, Kind::Person, "another AI asks", true)});
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    Window w(*store, View::HideBus);
    w.pump();
    std::uint64_t open = 0;
    std::vector<Entry> got;
    CHECK(sync_ns::read_replicated_session_transcript(*w.win, 4, open, got));
    CHECK(got.size() == 2);
    const auto hidden_head = w.win->get(sync_ns::kKindSessionTranscript, "4");
    CHECK(hidden_head.has_value());
    w.win->set_transcript_view(View::Full);
    w.pump();
    CHECK(sync_ns::read_replicated_session_transcript(*w.win, 4, open, got));
    CHECK(same_entries(got, whole_of(in)));
    const auto full_head = w.win->get(sync_ns::kKindSessionTranscript, "4");
    CHECK(full_head.has_value() && full_head->value != hidden_head->value);
}

}  // namespace

// Every kind and mark of v1's SessionEntry crosses the store and the link as it was; a mark past the text is refused.
void test_kinds_and_marks_reach_the_window() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "marks");
    sync_ns::TranscriptLog log;
    std::vector<Entry> entries{make(1, Kind::Person, "go"), make(1, Kind::Tool, "Bash: ls"),
                               make(1, Kind::Bus, "nexus/rowan\nhello\n\nhi"), make(1, Kind::CommandNotice, "Plain.\n\nwhy"),
                               make(1, Kind::CommandNotice, "Context compacted."),
                               make(1, Kind::CommandNotice, "Switched to pat@example.org (work)")};
    entries[3].detail_start = 8;
    entries[3].answer = true;
    entries[4].compaction = true;
    entries[5].account_email_end = 27;
    const auto in = input_of(3, entries);
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    sync_ns::MemoryChannelPair pair;
    sync_ns::ServerSync srv(*store, pair.server_side());
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(pair.window_side());
    pump(srv, win);
    std::uint64_t open = 9;
    std::vector<Entry> got;
    CHECK(sync_ns::read_session_transcript(win, 3, open, got));
    CHECK(same_entries(got, whole_of(in)));
    // A mark alone that changes rewrites its entry.
    auto next = in;
    next.transcript_entries[1].text = "Bash: ls";
    next.transcript_entries[3].answer = false;
    CHECK(sync_ns::publish_session_projection(*store, next, nullptr, &log).is_ok());
    CHECK(count_kind(last_tx(*store), sync_ns::kKindSessionTranscriptEntry, store_ns::HistoryOp::Put) == 1);

    Entry bad = entries[3];
    bad.entry_seq = 4;
    std::uint64_t sid = 0;
    Entry out;
    CHECK(sync_ns::decode_transcript_entry(sync_ns::encode_transcript_entry(3, bad, false), sid, out));
    CHECK(out.detail_start == 8);
    bad.detail_start = static_cast<std::uint32_t>(bad.text.size() + 1);
    CHECK(!sync_ns::decode_transcript_entry(sync_ns::encode_transcript_entry(3, bad, false), sid, out));
}

// Which entries each view shows (v1 src/peer_talk.cpp peerShown and window.star's hide kinds).
void test_views_of_tools_and_bus_messages() {
    const auto shown = [](View view, const std::vector<Entry>& entries, std::uint64_t open) {
        std::string out;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const Entry* next = i + 1 < entries.size() ? &entries[i + 1] : nullptr;
            out += sync_ns::transcript_visible_in(view, entries[i],
                                                  sync_ns::fold_shows_peer_reply(entries[i], next, open)) ? 'x' : '.';
        }
        return out;
    };
    const std::vector<Entry> peer{make(1, Kind::Bus, "nexus/a\nq", true), make(1, Kind::Tool, "Read: a", true),
                                  make(1, Kind::Ai, "Shall I?", true)};
    CHECK(shown(View::Full, peer, 0) == "xxx");
    CHECK(shown(View::HideBus, peer, 0) == ".xx");
    CHECK(shown(View::FoldPeers, peer, 0) == "..x");
    CHECK(shown(View::FoldPeers, peer, 1) == "...");   // its turn is not over
    auto more = peer;
    more.push_back(make(1, Kind::Tool, "Read: b", true));
    CHECK(shown(View::FoldPeers, more, 0) == "....");  // the turn went on: the question did not end it
    more = peer;
    more.push_back(make(1, Kind::Bus, "nexus/b\nz", true));
    CHECK(shown(View::FoldPeers, more, 1) == "..x.");  // another message came after it
    more = peer;
    more.push_back(make(1, Kind::Ai, "On it."));
    CHECK(shown(View::FoldPeers, more, 1) == "..xx");  // the person wrote into the turn
    // The person's own turn: its tool line is the window's to hide, a message steered into it is not sent.
    const std::vector<Entry> own{make(2, Kind::Person, "go"), make(2, Kind::Tool, "Read: a"), make(2, Kind::Bus, "x\ny")};
    CHECK(shown(View::HideBus, own, 2) == "xx." && shown(View::FoldPeers, own, 2) == "xx.");
}

// A reply of 200 chunks: the window holds each at the next tick, the bytes sent stay in proportion to the text
// (each chunk once, its small frame, and the whole once when it is sealed), and nothing of the pieces is left.
void test_a_growing_reply_is_sent_by_change() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "growth");
    sync_ns::TranscriptLog log;
    std::vector<Entry> old;
    for (int i = 0; i < 500; ++i) old.push_back(make(1, Kind::Ai, std::string(400, 'o')));
    auto in = input_of(7, old);
    in.open_turn_id = 2;
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    sync_ns::MemoryChannelPair pair;
    CountingTransport link(pair.server_side());
    sync_ns::ServerSync srv(*store, link);
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(pair.window_side());
    pump(srv, win);

    link.state_bytes = 0;
    std::uint64_t largest = 0;
    for (int i = 0; i < 200; ++i) {
        in.growing_text += "chunk " + std::to_string(i) + std::string(90, '.');
        CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
        const auto before = link.state_bytes;
        CHECK(srv.tick().is_ok());
        CHECK(win.tick().is_ok());
        largest = std::max(largest, link.state_bytes - before);
        std::uint64_t open = 0;
        std::vector<Entry> got;
        CHECK(sync_ns::read_session_transcript(win, 7, open, got));
        CHECK(got.size() == 501 && got.back().text == in.growing_text && !got.back().sealed && open == 2);
    }
    const std::uint64_t text = in.growing_text.size();
    CHECK(link.state_bytes < text + 200 * 600);
    CHECK(largest < 800);   // the last chunk costs what the first did
    in.transcript_entries.push_back(make(2, Kind::Ai, in.growing_text));
    in.growing_text.clear();
    in.open_turn_id = 0;
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    pump(srv, win);
    CHECK(store->list(sync_ns::kKindSessionTranscriptGrowth).empty());
    CHECK(win.list(sync_ns::kKindSessionTranscriptGrowth).empty());
    std::uint64_t open = 9;
    std::vector<Entry> got;
    CHECK(sync_ns::read_session_transcript(win, 7, open, got) && same_entries(got, whole_of(in)));
}

// Text that changed before its end is written again whole; a failed commit, another log and a shorter text too.
void test_growth_follows_the_store() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "growth-store");
    sync_ns::TranscriptLog log;
    auto in = input_of(7, {make(1, Kind::Person, "go")});
    in.open_turn_id = 1;
    const auto publish = [&](sync_ns::TranscriptLog& by, const std::string& text) {
        in.growing_text = text;
        CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &by).is_ok());
        std::uint64_t open = 0;
        std::vector<Entry> got;
        CHECK(sync_ns::read_session_transcript(*store, 7, open, got) && same_entries(got, whole_of(in)));
        return store->list(sync_ns::kKindSessionTranscriptGrowth).size();
    };
    CHECK(publish(log, "a") == 1);
    CHECK(publish(log, "ab") == 2);
    CHECK(publish(log, "abc") == 3);
    CHECK(publish(log, "xbc") == 1);
    CHECK(publish(log, "xbcd") == 2);
    CHECK(publish(log, "xb") == 1);
    in.growing_text = "xbz";
    store->set_max_payload_for_test(1);
    CHECK(!sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    store->set_max_payload_for_test(0x7FFFFFFFu);
    CHECK(publish(log, "xbz!") == 2);
    sync_ns::TranscriptLog other;
    CHECK(publish(other, "xbz!?") == 3);    // read back from the store, and grown from there
    CHECK(publish(other, "") == 0);
}

// FoldPeers is sent nothing while a peer turn's reply grows, and the next reply reads clean after it.
void test_hidden_growth_costs_nothing() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "growth-hidden");
    sync_ns::TranscriptLog log;
    auto in = input_of(7, {make(1, Kind::Person, "go")});
    in.open_turn_id = 1;
    in.growing_text = "shown";
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    sync_ns::MemoryChannelPair pair;
    CountingTransport link(pair.server_side());
    sync_ns::ServerSync srv(*store, link);
    CHECK(srv.start().is_ok());
    sync_ns::WindowOptions wo;
    wo.view = View::FoldPeers;
    sync_ns::WindowSync win(pair.window_side(), wo);
    pump(srv, win);
    const auto window_text = [&] {
        std::uint64_t open = 0;
        std::vector<Entry> got;
        CHECK(sync_ns::read_session_transcript(win, 7, open, got));
        return got.back().text;
    };
    CHECK(window_text() == "shown");
    // In one step the reply is sealed and a peer turn's begins, in the same pieces.
    in.transcript_entries.push_back(make(1, Kind::Ai, "shown"));
    in.transcript_entries.push_back(make(2, Kind::Bus, "nexus/a\nhi", true));
    in.open_turn_id = 2;
    in.growing_peer = true;
    in.growing_text = "hid";
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    pump(srv, win);
    CHECK(window_text() == "shown");
    link.state_bytes = 0;
    in.growing_text += "den";
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    pump(srv, win);
    CHECK(link.state_bytes == 0 && window_text() == "shown");
    for (const auto& rec : win.list(sync_ns::kKindSessionTranscriptGrowth)) {
        const std::string raw(rec.value.begin(), rec.value.end());
        CHECK(raw.find("hid") == std::string::npos && raw.find("den") == std::string::npos);
    }
    in.transcript_entries.push_back(make(2, Kind::Ai, "hidden", true));
    in.open_turn_id = 3;
    in.growing_peer = false;
    in.growing_text = "new";
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    pump(srv, win);
    CHECK(window_text() == "new");
}

// Older entries on request: a first picture of the newest, the rest when wanted, and the same transcript in the end.
void test_history_on_request() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "history");
    sync_ns::TranscriptLog log;
    std::vector<Entry> entries;
    for (int i = 0; i < 1000; ++i) entries.push_back(make(1, Kind::Ai, std::to_string(i) + std::string(400, '.')));
    auto in = input_of(7, entries);
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    auto small = input_of(8, {make(1, Kind::Person, "short")});
    CHECK(sync_ns::publish_session_projection(*store, small, nullptr, &log).is_ok());

    sync_ns::MemoryChannelPair pair;
    CountingTransport link(pair.server_side());
    sync_ns::ServerSync srv(*store, link);
    CHECK(srv.start().is_ok());
    sync_ns::WindowOptions wo;
    wo.history_on_request = true;
    sync_ns::WindowSync win(pair.window_side(), wo);
    pump(srv, win);
    CHECK(win.ready());
    CHECK(win.history_first(7) == 1000 - sync_ns::kHistoryTailEntries + 1);
    CHECK(win.history_first(8) == 1);
    CHECK(link.state_bytes < 16u * 600u);     // nothing of the other 984
    pump(srv, win);
    CHECK(win.history_first(7) > 1);          // and none of it unasked

    // A change to an entry it does not hold is not kept; the entry comes with its page, as it is by then.
    in.transcript_entries[3].text = "rewritten";
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    pump(srv, win);
    CHECK(win.list(sync_ns::kKindSessionTranscriptEntry, sync_ns::transcript_entry_prefix(7)).size() == 16);

    win.want_history(7);
    pump(srv, win, 12);
    CHECK(win.history_first(7) == 1);
    std::uint64_t open = 9;
    std::vector<Entry> got;
    CHECK(sync_ns::read_session_transcript(win, 7, open, got) && same_entries(got, whole_of(in)));

    // The conversation is cleared and begun again, far shorter than where another window starts: it asks by itself.
    sync_ns::MemoryChannelPair pair2;
    sync_ns::ServerSync srv2(*store, pair2.server_side());
    CHECK(srv2.start().is_ok());
    sync_ns::WindowSync win2(pair2.window_side(), wo);
    pump(srv2, win2);
    CHECK(win2.history_first(7) == 985);
    in.transcript_entries = {make(5, Kind::Person, "again"), make(5, Kind::Ai, "yes")};
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    pump(srv2, win2);
    CHECK(win2.history_first(7) == 1);

    // Hide mode changed with nothing written meanwhile: other rows at the same sequence, which what draws must hear of.
    const auto at = win2.applied_seq(), arrived = win2.uncounted_arrivals();
    win2.set_transcript_view(sync_ns::TranscriptView::HideBus);
    pump(srv2, win2);
    CHECK(win2.applied_seq() == at && win2.uncounted_arrivals() > arrived);
    CHECK(sync_ns::read_session_transcript(win2, 7, open, got) && same_entries(got, whole_of(in)));
}

// A window's own handover keeps where it starts, and the server's keeps that it asked for tails.
void test_history_survives_a_handover_of_either_end() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "history-swap");
    sync_ns::TranscriptLog log;
    std::vector<Entry> entries;
    for (int i = 0; i < 40; ++i) entries.push_back(make(1, Kind::Ai, std::to_string(i)));
    const auto in = input_of(7, entries);
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    sync_ns::MemoryChannelPair pair;
    auto srv = std::make_unique<sync_ns::ServerSync>(*store, pair.server_side());
    CHECK(srv->start().is_ok());
    sync_ns::WindowOptions wo;
    wo.history_on_request = true;
    auto win = std::make_unique<sync_ns::WindowSync>(pair.window_side(), wo);
    pump(*srv, *win);
    CHECK(win->history_first(7) == 25);

    store_ns::Bytes server_state;
    CHECK(srv->save_handover(server_state).is_ok());
    srv = std::make_unique<sync_ns::ServerSync>(*store, pair.server_side());
    CHECK(srv->start().is_ok() && srv->restore_handover(server_state).is_ok());
    store_ns::Bytes window_state;
    CHECK(win->save_handover(window_state).is_ok());
    auto next = std::make_unique<sync_ns::WindowSync>(pair.window_side(), wo);
    CHECK(next->restore_handover(window_state).is_ok());
    CHECK(next->history_first(7) == 25);
    win->want_history(7);
    CHECK(win->tick().is_ok() && srv->tick().is_ok() && win->tick().is_ok());
    CHECK(win->history_first(7) == 1);      // the swapped server answers a window that said no new hello
    win.reset();
    next->want_history(7);
    pump(*srv, *next);
    std::uint64_t open = 9;
    std::vector<Entry> got;
    CHECK(next->history_first(7) == 1);
    CHECK(sync_ns::read_session_transcript(*next, 7, open, got) && same_entries(got, whole_of(in)));
}

// Pages for the views that hide entries: each is judged by itself, and hidden ones only leave gaps. A change of view
// with a page on its way ends in the new view's transcript, whole, whichever of the two comes first.
void test_history_in_every_view() {
    store_ns::MemFs fs;
    auto store = open_store(fs, "history-views");
    sync_ns::TranscriptLog log;
    std::vector<Entry> entries;
    for (std::uint64_t turn = 1; turn <= 120; ++turn) {
        const std::string n = std::to_string(turn);
        const bool peer = turn % 2 == 0;
        entries.push_back(peer ? make(turn, Kind::Bus, "nexus/a\nmail " + n, true) : make(turn, Kind::Person, "ask " + n));
        entries.push_back(make(turn, Kind::Tool, "Read: " + n, peer));
        entries.push_back(make(turn, Kind::Ai, turn % 6 == 0 ? "Shall I " + n + "?" : "said " + n, peer));
    }
    const auto in = input_of(7, entries);
    CHECK(sync_ns::publish_session_projection(*store, in, nullptr, &log).is_ok());
    const auto want = [&](View view) {
        std::vector<Entry> out;
        const auto all = whole_of(in);
        for (std::size_t i = 0; i < all.size(); ++i) {
            const Entry* next = i + 1 < all.size() ? &all[i + 1] : nullptr;
            if (sync_ns::transcript_visible_in(view, all[i], sync_ns::fold_shows_peer_reply(all[i], next, 0)))
                out.push_back(all[i]);
        }
        return out;
    };
    for (const View view : {View::Full, View::HideBus, View::FoldPeers}) {
        sync_ns::MemoryChannelPair pair;
        sync_ns::ServerSync srv(*store, pair.server_side());
        CHECK(srv.start().is_ok());
        sync_ns::WindowOptions wo;
        wo.history_on_request = true;
        wo.view = view;
        sync_ns::WindowSync win(pair.window_side(), wo);
        pump(srv, win, 2);
        CHECK(win.history_first(7) > 1);
        win.want_history(7);
        pump(srv, win);
        std::uint64_t open = 9;
        std::vector<Entry> got;
        CHECK(win.history_first(7) == 1);
        CHECK(sync_ns::read_session_transcript(win, 7, open, got) && same_entries(got, want(view)));

        for (const View next : {View::FoldPeers, View::Full, View::HideBus}) {
            win.set_transcript_view(View::Full);
            CHECK(win.tick().is_ok() && srv.tick().is_ok() && win.tick().is_ok());  // a snapshot in, an ask out
            CHECK(srv.tick().is_ok());                                              // its page on the way
            win.set_transcript_view(next);
            pump(srv, win);
            CHECK(win.history_first(7) == 1);
            CHECK(sync_ns::read_session_transcript(win, 7, open, got) && same_entries(got, want(next)));
        }
    }
}

void test_entry_keys_parse() {
    std::uint64_t sid = 0, seq = 0;
    CHECK(sync_ns::parse_transcript_entry_key(sync_ns::transcript_entry_key(42, 0xABCDEF), sid, seq));
    CHECK(sid == 42 && seq == 0xABCDEF);
    for (const char* bad : {"", "/0000000000000001", "7/1", "7/000000000000000g", "x/0000000000000001",
                            "7/00000000000000011", "70000000000000001"}) {
        CHECK(!sync_ns::parse_transcript_entry_key(bad, sid, seq));
    }
}

int main() {
    test_history_on_request();
    test_history_survives_a_handover_of_either_end();
    test_history_in_every_view();
    test_entry_keys_parse();
    test_a_growing_reply_is_sent_by_change();
    test_growth_follows_the_store();
    test_hidden_growth_costs_nothing();
    test_kinds_and_marks_reach_the_window();
    test_views_of_tools_and_bus_messages();
    test_append_writes_one_entry_and_the_head();
    test_earlier_change_rewrites_that_position_only();
    test_session_keys_do_not_overlap();
    test_legacy_whole_record_is_read_and_rewritten();
    test_log_memory_follows_the_store();
    test_head_written_between_plan_and_commit();
    test_records_refuse_what_they_do_not_hold();
    test_window_gets_the_change_and_resumes_from_its_position();
    test_views_match_the_whole_record_projection();
    test_view_change_moves_the_head();
    std::printf("transcript log tests passed (%d checks)\n", g_checks.load());
    return 0;
}
