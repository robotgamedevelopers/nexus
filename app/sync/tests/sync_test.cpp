#include "wire.h"
#include "session_info.h"
#include "dashboards.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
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

store_ns::Bytes bytes_of(const std::string& s) { return store_ns::Bytes(s.begin(), s.end()); }
std::string str_of(const store_ns::Bytes& b) { return std::string(b.begin(), b.end()); }


// Caught up: every transaction after the window's applied_seq touches only the dedup kind, which
// is never streamed (a command's drained mark is such a transaction).
bool caught_up(store_ns::Store& store, const sync_ns::WindowSync& win) {
    const std::uint64_t applied = win.applied_seq();
    if (applied == store.seq()) return true;
    if (applied > store.seq()) return false;
    std::vector<store_ns::WatchEvent> evs;
    if (!store.poll_watches(applied, evs).is_ok()) return false;
    for (const auto& ev : evs) {
        if (ev.kind != sync_ns::kSyncDedupKind) return false;
    }
    return true;
}

// A transport that refuses sends the way a full link queue does ("tx queue full"): the next
// fail_next[ch] sends on a channel, or all of them while refuse_all[ch].
class FlakyTransport final : public sync_ns::ChannelTransport {
public:
    explicit FlakyTransport(sync_ns::ChannelTransport& inner) : inner_(inner) {}
    std::map<std::string, int> fail_next;
    std::map<std::string, bool> refuse_all;
    int refused = 0;
    std::string captured;
    sync_ns::Status send(const std::string& ch, const void* data, std::size_t size) override {
        if (refuse_all[ch] || (fail_next[ch] > 0 && fail_next[ch]-- > 0)) {
            ++refused;
            return sync_ns::Status::make(sync_ns::Code::Busy, "tx queue full");
        }
        if (ch == sync_ns::kChannelState) captured.append(static_cast<const char*>(data), size);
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

void pump(sync_ns::ServerSync& srv, sync_ns::WindowSync& win, int rounds = 6) {
    for (int i = 0; i < rounds; ++i) {
        CHECK(win.tick().is_ok());
        CHECK(srv.tick().is_ok());
        CHECK(win.tick().is_ok());
    }
}

void test_peer_filter_on_wire() {
    using View = sync_ns::TranscriptView;
    using Kind = sync_ns::SyncedTranscriptKind;
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "peer-filter", store_ns::OpenOptions{}, store).is_ok());
    auto update = [&](std::string reply, bool sealed) {
        std::vector<sync_ns::SyncedTranscriptEntry> entries = {
            {1, 1, Kind::Person, true, false, "PERSON-VISIBLE"},
            {2, 1, Kind::Ai, true, false, "ANSWER-VISIBLE"},
            {3, 2, Kind::Person, true, false, "PEER-ENVELOPE", true},
            {4, 2, Kind::Ai, sealed, false, reply, true}};
        const auto value = sync_ns::encode_synced_transcript(42, sealed ? 0 : 2, entries);
        CHECK(store->transact([&](store_ns::Transaction& tx) {
            return tx.put(sync_ns::kKindSessionTranscript, "42", value);
        }).is_ok());
    };
    update("PEER-HISTORY", true);
    CHECK(store->transact([](store_ns::Transaction& tx) {
        return tx.put(sync_ns::kKindSessionTranscript, "9", sync_ns::encode_synced_transcript(
            9, 0, {{1, 1, Kind::Person, true, false, "OTHER-USER"}, {2, 1, Kind::Ai, true, false, "OTHER-ANSWER"}}));
    }).is_ok());
    sync_ns::MemoryChannelPair text_link;
    FlakyTransport narrow(text_link.server_side());
    sync_ns::ServerOptions text_opts;
    text_opts.text_session = "42";
    sync_ns::ServerSync text_server(*store, narrow, text_opts);
    CHECK(text_server.start().is_ok());
    sync_ns::WindowSync text_window(text_link.window_side());
    pump(text_server, text_window);
    CHECK(narrow.captured.find("ANSWER-VISIBLE") != std::string::npos);
    CHECK(narrow.captured.find("OTHER-") == std::string::npos);
    CHECK(narrow.captured.find("PERSON-VISIBLE") == std::string::npos);
    CHECK(narrow.captured.find("PEER-") == std::string::npos);
    sync_ns::MemoryChannelPair a, b;
    FlakyTransport air(a.server_side()), desk(b.server_side());
    sync_ns::ServerSync sa(*store, air), sb(*store, desk);
    CHECK(sa.start().is_ok() && sb.start().is_ok());
    sync_ns::WindowOptions opt;
    opt.client_id = "folded-first";
    opt.view = View::FoldPeers;
    sync_ns::WindowSync wa(a.window_side(), opt), wb(b.window_side());
    // sync.cmd can arrive before sync.state. The command creates a session,
    // but the server has not learned this window's transcript view yet.
    a.hold_window_to_server(sync_ns::kChannelState, true);
    CHECK(wa.send_command("probe", bytes_of("early")).is_ok());
    CHECK(wa.tick().is_ok());
    CHECK(sa.tick().is_ok());
    CHECK(sa.has_client(opt.client_id));
    CHECK(air.captured.empty());
    a.hold_window_to_server(sync_ns::kChannelState, false);
    pump(sa, wa);
    pump(sb, wb);
    CHECK(air.captured.find("PEER-") == std::string::npos);
    CHECK(air.captured.find("PERSON-VISIBLE") != std::string::npos);
    CHECK(air.captured.find("ANSWER-VISIBLE") != std::string::npos);
    CHECK(desk.captured.find("PEER-HISTORY") != std::string::npos);
    update("PEER-STREAM?", false);
    pump(text_server, text_window);
    CHECK(narrow.captured.find("PEER-") == std::string::npos);
    pump(sa, wa);
    pump(sb, wb);
    CHECK(air.captured.find("PEER-") == std::string::npos);
    CHECK(desk.captured.find("PEER-STREAM?") != std::string::npos);
    air.captured.clear();
    update("PEER-STREAM-MORE", false);
    pump(sa, wa);
    CHECK(air.captured.empty());
    CHECK(wa.send_hello(true).is_ok());
    pump(sa, wa);
    CHECK(air.captured.find("PEER-") == std::string::npos);
    update("Question for you?", true);
    pump(sa, wa);
    CHECK(air.captured.find("Question for you?") != std::string::npos);
    CHECK(air.captured.find("PEER-ENVELOPE") == std::string::npos);
    wa.set_transcript_view(View::Full);
    pump(sa, wa);
    CHECK(air.captured.find("PEER-ENVELOPE") != std::string::npos);
    air.captured.clear();
    wa.set_transcript_view(View::HideBus);
    pump(sa, wa);
    update("PEER-PROSE", true);
    pump(sa, wa);
    CHECK(air.captured.find("PEER-ENVELOPE") == std::string::npos);
    CHECK(air.captured.find("PEER-PROSE") != std::string::npos);

    // Reuse the server for a folded window. The disconnected Full session
    // must never stream its own deltas down the replacement window's link.
    // A full-view delta is waiting in the server outbox when the link changes.
    desk.refuse_all[sync_ns::kChannelState] = true;
    update("PEER-QUEUED", true);
    CHECK(sb.tick().is_ok());
    CHECK(sb.outbox_bytes() > 0);
    store_ns::Bytes queued;
    CHECK(sb.save_handover(queued).is_ok());
    {
        sync_ns::MemoryChannelPair other;
        FlakyTransport writer(other.server_side());
        sync_ns::ServerSync changed(*store, writer);
        changed.set_active_connection(2);
        CHECK(changed.restore_handover(queued).is_ok());
        CHECK(changed.start().is_ok());
        CHECK(changed.outbox_bytes() == 0);
        CHECK(changed.tick().is_ok());
        CHECK(writer.captured.empty());
    }
    sb.unbind_connection(1);
    sb.set_active_connection(2);
    desk.refuse_all[sync_ns::kChannelState] = false;
    desk.captured.clear();
    sync_ns::WindowOptions replacement;
    replacement.client_id = "folded-replacement";
    replacement.view = View::FoldPeers;
    sync_ns::WindowSync folded(b.window_side(), replacement);
    b.hold_window_to_server(sync_ns::kChannelState, true);
    CHECK(folded.tick().is_ok());
    CHECK(sb.tick().is_ok());
    CHECK(desk.captured.empty());
    b.hold_window_to_server(sync_ns::kChannelState, false);
    pump(sb, folded);
    CHECK(desk.captured.find("ANSWER-VISIBLE") != std::string::npos);
    CHECK(desk.captured.find("PEER-") == std::string::npos);

    desk.captured.clear();
    update("PEER-AFTER-SWITCH", true);
    pump(sb, folded);
    CHECK(desk.captured.find("PEER-") == std::string::npos);
    update("Still there?", true);
    pump(sb, folded);
    CHECK(desk.captured.find("Still there?") != std::string::npos);
    CHECK(desk.captured.find("PEER-") == std::string::npos);

    // Swap just the server with both sessions retained. No new hello comes
    // from the live window. Resume only its filtered stream, without a snapshot.
    store_ns::Bytes live;
    CHECK(sb.save_handover(live).is_ok());
    sb.stop();
    sync_ns::ServerSync resumed(*store, desk);
    CHECK(resumed.restore_handover(live).is_ok());
    CHECK(resumed.start().is_ok());
    CHECK(resumed.has_client(wb.client_id()) && resumed.has_client(folded.client_id()));
    desk.captured.clear();
    update("PEER-AFTER-SWAP", true);
    pump(resumed, folded);
    CHECK(desk.captured.find("PEER-") == std::string::npos);
    update("Still listening?", true);
    pump(resumed, folded);
    CHECK(desk.captured.find("Still listening?") != std::string::npos);
    CHECK(desk.captured.find("PEER-") == std::string::npos);
    CHECK(resumed.snapshots_sent() == 0);
    CHECK(folded.applied_seq() == store->seq());

    // Disconnect even the last active window. A swap in the gap must
    // preserve the absence of a stream, including on a reused link number.
    resumed.unbind_connection(2);
    CHECK(resumed.save_handover(live).is_ok());
    resumed.stop();
    sync_ns::ServerSync idle(*store, desk);
    idle.set_active_connection(2);
    CHECK(idle.restore_handover(live).is_ok());
    CHECK(idle.start().is_ok());
    desk.captured.clear();
    update("Anybody there?", true);
    CHECK(idle.tick().is_ok());
    CHECK(desk.captured.empty());
}

void test_kind_filter_snapshot_delta_and_resume() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "filtered", store_ns::OpenOptions{}, store).is_ok());
    CHECK(store->transact([](store_ns::Transaction& tx) {
        if (auto st = tx.put("private", "server-only", bytes_of("private")); !st.is_ok()) return st;
        if (auto st = tx.put(sync_ns::kKindPromptOutbox, "internal", bytes_of("private")); !st.is_ok()) return st;
        if (auto st = tx.put(sync_ns::kKindSessionPromptsApplied, "42", bytes_of("12345678")); !st.is_ok()) return st;
        return tx.put("session_transcript", "42", bytes_of("visible"));
    }).is_ok());

    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerOptions options;
    options.expose_kind = [](std::string_view kind) {
        return kind == "session_transcript" || kind == sync_ns::kKindPromptOutbox;
    };
    sync_ns::ServerSync server(*store, channels.server_side(), options);
    CHECK(server.start().is_ok());

    sync_ns::WindowOptions window_options;
    window_options.client_id = "filtered-window";
    sync_ns::WindowSync win(channels.window_side(), window_options);
    pump(server, win);
    CHECK(win.ready());
    CHECK(win.get("session_transcript", "42").has_value());
    // How far its prompts are applied goes with the transcript, though the filter does not name it; and never without.
    CHECK(win.get(sync_ns::kKindSessionPromptsApplied, "42").has_value());
    {
        sync_ns::MemoryChannelPair other;
        sync_ns::ServerOptions no_transcript;
        no_transcript.expose_kind = [](std::string_view kind) { return kind == "private"; };
        sync_ns::ServerSync narrow(*store, other.server_side(), no_transcript);
        CHECK(narrow.start().is_ok());
        sync_ns::WindowOptions narrow_options;
        narrow_options.client_id = "narrow-window";
        sync_ns::WindowSync narrow_win(other.window_side(), narrow_options);
        pump(narrow, narrow_win);
        CHECK(narrow_win.ready());
        CHECK(!narrow_win.get(sync_ns::kKindSessionPromptsApplied, "42").has_value());
    }
    CHECK(win.kinds().count("private") == 0);
    CHECK(win.kinds().count(sync_ns::kKindPromptOutbox) == 0);

    const auto before = win.applied_seq();
    CHECK(store->transact([](store_ns::Transaction& tx) {
        return tx.put("private", "new", bytes_of("private update"));
    }).is_ok());
    pump(server, win);
    CHECK(win.applied_seq() == before);
    win.on_link_reconnected();
    pump(server, win);
    CHECK(win.ready());
    CHECK(win.applied_seq() == before);
    CHECK(win.kinds().count("private") == 0);

    CHECK(store->transact([](store_ns::Transaction& tx) {
        if (auto st = tx.put("private", "other", bytes_of("mixed")); !st.is_ok()) return st;
        return tx.put("session_transcript", "42", bytes_of("visible delta"));
    }).is_ok());
    pump(server, win);
    CHECK(win.applied_seq() == store->seq());
    CHECK(str_of(win.get("session_transcript", "42")->value) == "visible delta");
    CHECK(win.kinds().count("private") == 0);
    CHECK(win.list("private").empty());
}

void test_initial_snapshot_chunking_and_live_deltas() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s1", store_ns::OpenOptions{}, store).is_ok());

    for (int i = 0; i < 12; ++i) {
        CHECK(store->transact([&](store_ns::Transaction& tx) {
            return tx.put("cards", "c" + std::to_string(i), bytes_of("payload-" + std::to_string(i)));
        }).is_ok());
    }
    CHECK(store->transact([&](store_ns::Transaction& tx) {
        return tx.put("config", "mode", bytes_of("max-width"));
    }).is_ok());

    sync_ns::MemoryChannelPair channels;
    channels.set_max_read_chunk(17);  // Arbitrary tiny partial reads across frame boundaries!

    sync_ns::ServerOptions sopt;
    sopt.max_chunk_bytes = 64;  // Forces multiple SnapshotChunk messages
    sync_ns::ServerSync srv(*store, channels.server_side(), sopt);
    CHECK(srv.start().is_ok());

    sync_ns::WindowOptions wopt;
    wopt.client_id = "win-a";
    sync_ns::WindowSync win(channels.window_side(), wopt);

    std::uint64_t watch_last_seq = 0;
    std::vector<std::string> watched_keys;
    auto wid = win.watch(store_ns::WatchFilter{"cards", ""}, [&](const store_ns::WatchBatch& b) {
        watch_last_seq = b.tx_seq;
        // Verify watch callback can safely query WindowSync without deadlocking mu_!
        CHECK(win.applied_seq() == b.tx_seq);
        for (const auto& ev : b.events) watched_keys.push_back(ev.key);
    });

    pump(srv, win, 20);
    CHECK(win.ready());
    CHECK(win.applied_seq() == store->seq());
    CHECK(srv.snapshots_sent() == 1);
    CHECK(win.snapshots_applied() == 1);
    CHECK(win.list("cards").size() == 12);
    CHECK(str_of(win.get("config", "mode")->value) == "max-width");
    CHECK(watch_last_seq == 13);

    // Live multi-record atomic transaction delta
    watched_keys.clear();
    CHECK(store->transact([&](store_ns::Transaction& tx) {
        CHECK(tx.put("cards", "c100", bytes_of("new-card")).is_ok());
        CHECK(tx.erase("cards", "c0").is_ok());
        return tx.put("runs", "r1", bytes_of("running"));
    }).is_ok());

    pump(srv, win, 10);
    CHECK(win.applied_seq() == 14);
    CHECK(srv.snapshots_sent() == 1);
    CHECK(srv.deltas_sent() == 1);
    CHECK(win.deltas_applied() == 1);
    CHECK(!win.get("cards", "c0").has_value());
    CHECK(str_of(win.get("cards", "c100")->value) == "new-card");
    CHECK(str_of(win.get("runs", "r1")->value) == "running");
    CHECK(watched_keys.size() == 2);

    win.unwatch(wid);
}

void test_outage_catchup_and_compaction_snapshot_fallback() {
    store_ns::MemFs fs;
    store_ns::OpenOptions sopt;
    sopt.max_history_entries = 4;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s2", sopt, store).is_ok());

    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync srv(*store, channels.server_side());
    CHECK(srv.start().is_ok());

    sync_ns::WindowSync win(channels.window_side());
    pump(srv, win);
    CHECK(win.ready() && win.applied_seq() == 0);

    // Outage while 2 transactions commit (within history retention)
    channels.set_outage(true);
    CHECK(store->transact([&](store_ns::Transaction& tx) { return tx.put("cards", "a", bytes_of("1")); }).is_ok());
    CHECK(store->transact([&](store_ns::Transaction& tx) { return tx.put("cards", "b", bytes_of("2")); }).is_ok());
    channels.drop_channel_queues(sync_ns::kChannelState);
    channels.set_outage(false);
    win.on_link_reconnected();

    pump(srv, win);
    CHECK(win.applied_seq() == 2);
    CHECK(srv.snapshots_sent() == 0);  // Caught up strictly incrementally!
    CHECK(srv.deltas_sent() == 2);

    // Outage while history trims past applied_seq -> must fall back to atomic snapshot
    channels.set_outage(true);
    for (int i = 0; i < 8; ++i) {
        CHECK(store->transact([&](store_ns::Transaction& tx) {
            return tx.put("cards", "x" + std::to_string(i), bytes_of(std::to_string(i)));
        }).is_ok());
    }
    CHECK(store->compact().is_ok());
    CHECK(store->history_floor_seq() > win.applied_seq() + 1);
    channels.drop_channel_queues(sync_ns::kChannelState);
    channels.set_outage(false);
    win.on_link_reconnected();

    pump(srv, win);
    CHECK(win.applied_seq() == store->seq());
    CHECK(srv.snapshots_sent() == 1);
    CHECK(win.get("cards", "x7").has_value());

    // Fully trimmed store (history_ empty, floor == seq_): client at seq_ - 1 MUST receive a snapshot
    // rather than an empty delta (H5 sync/store floor agreement).
    {
        store_ns::MemFs fmem;
        store_ns::OpenOptions fopts;
        fopts.max_history_bytes = 64; // 128-byte tx trims entire history into floor_records_
        fopts.auto_compact_bytes = 0;
        std::unique_ptr<store_ns::Store> fstore;
        CHECK(store_ns::Store::open(fmem, "fully_trimmed", fopts, fstore).is_ok());
        CHECK(fstore->transact([&](store_ns::Transaction& tx) {
            return tx.put("cards", "init", bytes_of("v1"));
        }).is_ok());

        sync_ns::MemoryChannelPair fch;
        sync_ns::ServerSync fsrv(*fstore, fch.server_side());
        CHECK(fsrv.start().is_ok());
        sync_ns::WindowSync fwin(fch.window_side());
        fwin.on_link_reconnected();
        pump(fsrv, fwin);
        CHECK(fwin.applied_seq() == 1);
        const std::uint64_t snaps_before = fsrv.snapshots_sent();

        // Outage while a single 128-byte commit fully trims history (floor == seq == 2, client at seq - 1 == 1)
        fch.set_outage(true);
        const store_ns::Bytes big_val(128, static_cast<std::uint8_t>('Z'));
        CHECK(fstore->transact([&](store_ns::Transaction& tx) {
            return tx.put("cards", "trimmed_last", big_val);
        }).is_ok());
        CHECK(fstore->seq() == 2);
        CHECK(fstore->history_floor_seq() == 2);
        CHECK(fstore->history().empty());
        fch.drop_channel_queues(sync_ns::kChannelState);
        fch.set_outage(false);
        fwin.on_link_reconnected();

        pump(fsrv, fwin);
        if (fwin.applied_seq() != 2 || fsrv.snapshots_sent() <= snaps_before) {
            std::fprintf(stderr, "RED-FIRST sync missed seq=2 on fully-trimmed store: applied=%llu snaps=%llu\n",
                         static_cast<unsigned long long>(fwin.applied_seq()),
                         static_cast<unsigned long long>(fsrv.snapshots_sent() - snaps_before));
        }
        CHECK(fsrv.snapshots_sent() > snaps_before);
        CHECK(fwin.applied_seq() == 2);
        CHECK(fwin.get("cards", "trimmed_last").has_value());
        CHECK(fwin.get("cards", "trimmed_last")->value == big_val);
    }

    // Corrupt / gapped DeltaBatch injection must refuse OutOfOrder without altering replica!
    store_ns::Writer wg;
    wg.u64(win.applied_seq() + 5);
    wg.u64(win.applied_seq() + 6);
    wg.u32(1);
    wg.u8(static_cast<std::uint8_t>(store_ns::HistoryOp::Put));
    wg.str("cards");
    wg.str("evil");
    wg.u64(999);
    wg.u16(1); wg.u16(0); wg.u16(1);
    wg.bytes(bytes_of("bad"));
    channels.inject_server_to_window(
        sync_ns::kChannelState,
        sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::DeltaBatch, wg.out()));
    CHECK(win.tick().is_ok());  // Returns ok while absorbing ResyncRequest path; refusal tracked!
    CHECK(win.out_of_order_refusals() == 1);
    CHECK(!win.get("cards", "evil").has_value());
}

// The store moves on each time the snapshot is read, further than its history goes back: no try holds everything, and an
// empty one is never sent in its place.
void test_a_snapshot_that_could_not_be_read_blanks_no_window() {
    store_ns::MemFs fs;
    store_ns::OpenOptions sopt;
    sopt.max_history_entries = 2;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s-moving", sopt, store).is_ok());
    const auto put = [&](const std::string& key) {
        CHECK(store->transact([&](store_ns::Transaction& tx) { return tx.put("cards", key, bytes_of(key)); }).is_ok());
    };
    for (int i = 0; i < 6; ++i) put("c" + std::to_string(i));

    bool moving = false, writing = false;
    int more = 0;
    sync_ns::ServerOptions opt;
    opt.expose_kind = [&](std::string_view) {
        if (!moving || writing) return true;    // the server's own watcher asks this of what is written here
        writing = true;
        for (int i = 0; i < 4; ++i) put("more" + std::to_string(more++));
        writing = false;
        return true;
    };
    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync srv(*store, channels.server_side(), opt);
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(channels.window_side());
    pump(srv, win);
    CHECK(win.ready() && win.list("cards").size() == 6 && win.snapshots_applied() == 1);

    moving = true;
    win.on_link_reconnected();
    CHECK(win.send_hello(true).is_ok());
    const auto asked = srv.tick();
    CHECK(asked.code == sync_ns::Code::Failed);
    CHECK(more >= 4 && srv.snapshots_sent() == 1);
    CHECK(win.tick().is_ok());
    CHECK(win.list("cards").size() == 6 && win.snapshots_applied() == 1);

    // The link ended with that step (engine.cpp step_link); on the next one the window asks again.
    moving = false;
    win.on_link_reconnected();
    pump(srv, win);
    CHECK(win.ready() && win.list("cards").size() == 6u + static_cast<std::size_t>(more));
}

void test_reconnect_supersedes_refused_resync() {
    sync_ns::MemoryChannelPair link;
    FlakyTransport writer(link.window_side());
    sync_ns::WindowSync win(writer);
    CHECK(win.send_hello().is_ok());
    writer.captured.clear();
    writer.refuse_all[sync_ns::kChannelState] = true;
    store_ns::Writer gap;
    gap.u64(1);
    gap.u64(2);
    gap.u32(0);
    link.inject_server_to_window(sync_ns::kChannelState, sync_ns::wire::encode_frame(
        sync_ns::SyncVersion{}, sync_ns::wire::MsgType::DeltaBatch, gap.out()));
    CHECK(win.tick().is_ok());
    CHECK(win.out_of_order_refusals() == 1 && writer.refused == 1);
    win.on_link_reconnected();
    writer.refuse_all[sync_ns::kChannelState] = false;
    CHECK(win.tick().is_ok());
    store_ns::Bytes frames(writer.captured.begin(), writer.captured.end()), body;
    sync_ns::wire::FrameHeader hdr;
    bool got = false;
    CHECK(sync_ns::wire::pop_frame(frames, hdr, body, got).is_ok());
    CHECK(got && hdr.type == sync_ns::wire::MsgType::WindowHello && frames.empty());
}

// What a window hears with its mark even and unchanged is news; what a new link or a snapshot brings is not.
void test_catch_up_mark() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s-mark", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair link;
    sync_ns::ServerSync srv(*store, link.server_side());
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(link.window_side());
    const auto put = [&](const char* key) {
        CHECK(store->transact([&](store_ns::Transaction& tx) { return tx.put("cards", key, bytes_of("v")); }).is_ok());
    };
    CHECK(win.catch_up_mark() % 2 == 1);     // it has heard nothing yet
    put("before");
    pump(srv, win);
    const auto live = win.catch_up_mark();
    CHECK(win.get("cards", "before").has_value() && live % 2 == 0);
    put("news");
    pump(srv, win);
    CHECK(win.get("cards", "news").has_value() && win.catch_up_mark() == live);

    link.drop_channel_queues(sync_ns::kChannelState);
    put("away");
    win.on_link_reconnected();
    CHECK(win.catch_up_mark() % 2 == 1);
    CHECK(win.tick().is_ok());
    CHECK(win.catch_up_mark() % 2 == 1);     // the server has not answered
    pump(srv, win);
    const auto back = win.catch_up_mark();
    CHECK(win.get("cards", "away").has_value() && back % 2 == 0 && back > live);
    // A link that comes back with nothing missed is caught up at the hello.
    win.on_link_reconnected();
    pump(srv, win);
    CHECK(win.catch_up_mark() % 2 == 0 && win.catch_up_mark() > back);
    const auto same = win.catch_up_mark();
    put("later");
    pump(srv, win);
    CHECK(win.get("cards", "later").has_value() && win.catch_up_mark() == same);
    // A snapshot over a link that held brings what was there: no news.
    CHECK(win.send_hello(/*force_resync=*/true).is_ok());
    pump(srv, win);
    CHECK(win.catch_up_mark() % 2 == 0 && win.catch_up_mark() > same);
}

void test_handover_zero_resync_and_idempotent_commands() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s3", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair channels;
    auto srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    int real_executions = 0;
    auto handler = [&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& res) {
        ++real_executions;
        res.cmd_seq = cmd.cmd_seq;
        auto pst = tx.put("cmds", cmd.name + ":" + std::to_string(cmd.cmd_seq), cmd.payload);
        if (!pst.is_ok()) return pst;
        res.accepted = true;
        res.code = 0u;
        res.payload = bytes_of("ack-" + std::to_string(cmd.cmd_seq));
        return store_ns::Status::ok();
    };
    srv->set_command_handler(handler);
    CHECK(srv->start().is_ok());

    sync_ns::WindowOptions win_opts;
    win_opts.client_id = "w-swap";
    auto win = std::make_unique<sync_ns::WindowSync>(channels.window_side(), win_opts);
    pump(*srv, *win);

    // Send command 1 & verify execution
    std::uint64_t seq1 = 0;
    CHECK(win->send_command("prompt", bytes_of("hello"), &seq1).is_ok());
    pump(*srv, *win);
    CHECK(real_executions == 1 && srv->executed_cmds() == 1);
    auto acks = win->take_command_results();
    CHECK(acks.size() == 1 && acks[0].cmd_seq == 1 && str_of(acks[0].payload) == "ack-1");

    // Queue command 2 BEFORE outage so it stays pending, then snapshot WindowSync handover!
    channels.set_outage(true);
    std::uint64_t seq2 = 0;
    CHECK(win->send_command("prompt", bytes_of("during-swap"), &seq2).is_ok());
    CHECK(seq2 == 2 && win->pending_command_count() == 1);

    store_ns::Bytes win_ho, srv_ho;
    CHECK(win->save_handover(win_ho).is_ok());
    CHECK(srv->save_handover(srv_ho).is_ok());
    std::uint64_t pre_swap_snaps = srv->snapshots_sent();

    // Commit another server record while BOTH application sides hot-swap!
    CHECK(store->transact([&](store_ns::Transaction& tx) {
        return tx.put("cards", "mid-swap", bytes_of("ok"));
    }).is_ok());

    srv->stop();
    srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    srv->set_command_handler(handler);
    CHECK(srv->restore_handover(srv_ho).is_ok());
    CHECK(srv->start().is_ok());

    win = std::make_unique<sync_ns::WindowSync>(channels.window_side());
    CHECK(win->restore_handover(win_ho).is_ok());
    CHECK(win->pending_command_count() == 1);
    channels.set_outage(false);

    pump(*srv, *win);
    CHECK(caught_up(*store, *win));
    CHECK(srv->snapshots_sent() == pre_swap_snaps);  // Zero full snapshot resync across Engine swap!
    CHECK(real_executions == 2);
    CHECK(win->pending_command_count() == 0);
    auto acks2 = win->take_command_results();
    CHECK(acks2.size() == 1 && acks2[0].cmd_seq == 2 && str_of(acks2[0].payload) == "ack-2");

    // Duplicate retry of cmd_seq 1 & 2 MUST dedup without re-running handler!
    for (std::uint64_t dup = 1; dup <= 2; ++dup) {
        store_ns::Writer wc;
        wc.str("w-swap");
        wc.u64(dup);
        wc.str("prompt");
        wc.bytes(bytes_of("retry"));
        channels.inject_window_to_server(
            sync_ns::kChannelCmd,
            sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::Command, wc.out()));
    }
    pump(*srv, *win);
    CHECK(real_executions == 2);
    CHECK(srv->deduped_cmds() == 2);
}

void test_lost_ack_command_only_handover() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "lost-ack", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync server(*store, channels.server_side());
    int executions = 0;
    server.set_command_handler([&](const auto& cmd, auto& tx, auto& result) {
        ++executions;
        result.accepted = true;
        return tx.put("turns", "prompt", cmd.payload);
    });
    CHECK(server.start().is_ok());
    sync_ns::WindowSync prior(channels.window_side());
    pump(server, prior);
    std::uint64_t seq = 0;
    CHECK(prior.send_command("submit", bytes_of("same prompt"), &seq).is_ok());
    CHECK(server.tick().is_ok());
    CHECK(executions == 1 && prior.pending_command_count() == 1);
    channels.drop_channel_queues(sync_ns::kChannelCmd);

    store_ns::Bytes handover;
    CHECK(prior.save_handover(handover, false).is_ok());
    FlakyTransport interrupted(channels.window_side());
    sync_ns::WindowSync replacement(interrupted);
    CHECK(replacement.restore_handover(handover, true).is_ok());
    CHECK(replacement.pending_command_count() == 1);
    CHECK(replacement.list("turns").empty());
    const auto before = server.snapshots_sent();
    interrupted.fail_next[sync_ns::kChannelState] = 1;
    CHECK(replacement.tick().is_ok());
    CHECK(replacement.pending_command_count() == 1);
    pump(server, replacement);
    CHECK(executions == 1 && server.deduped_cmds() == 1);
    CHECK(server.snapshots_sent() == before + 1);
    const auto result = replacement.take_command_result(seq);
    CHECK(result && result->accepted);
    CHECK(replacement.pending_command_count() == 0);
    const auto row = replacement.get("turns", "prompt");
    CHECK(row && str_of(row->value) == "same prompt");
}

void test_blobs_and_version_mismatch_refusals() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s4", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerOptions sopt;
    sopt.max_chunk_bytes = 50;
    sync_ns::ServerSync srv(*store, channels.server_side(), sopt);
    CHECK(srv.start().is_ok());

    std::string big_blob(230, 'B');
    CHECK(srv.put_blob("logo.png", bytes_of(big_blob)).is_ok());

    sync_ns::WindowSync win(channels.window_side());
    pump(srv, win);
    CHECK(win.request_blob("logo.png").is_ok());
    pump(srv, win);
    auto got_blob = win.get_blob("logo.png");
    CHECK(got_blob.has_value() && str_of(*got_blob) == big_blob);

    // Tampered handover CRC fails
    store_ns::Bytes ho;
    CHECK(win.save_handover(ho).is_ok());
    ho[ho.size() / 2] ^= 0x42u;
    sync_ns::WindowSync win_bad(channels.window_side());
    CHECK(win_bad.restore_handover(ho).code == sync_ns::Code::Failed);

    // Incompatible major wire version refused cleanly on BOTH handover & live wire: a window of a
    // later wire (3, needing 3) against this build.
    sync_ns::WindowOptions next_opt;
    next_opt.version.wire_major = 3;
    next_opt.version.min_reader_major = 3;
    sync_ns::MemoryChannelPair pair2;
    sync_ns::WindowSync win_v3(pair2.window_side(), next_opt);
    CHECK(win_v3.save_handover(ho).is_ok());
    sync_ns::WindowSync win_cur(channels.window_side());
    CHECK(win_cur.restore_handover(ho).code == sync_ns::Code::VersionMismatch);

    sync_ns::ServerSync srv_cur(*store, pair2.server_side());
    CHECK(srv_cur.start().is_ok());
    CHECK(win_v3.tick().is_ok());
    CHECK(srv_cur.tick().code == sync_ns::Code::VersionMismatch);
    const sync_ns::Status refused = win_v3.tick();
    CHECK(refused.code == sync_ns::Code::VersionMismatch);
    // One plain line, naming the end that is too old and what to do.
    CHECK(refused.message.find("sync server is too old") != std::string::npos);
    CHECK(refused.message.find("update the server") != std::string::npos);
    CHECK(win_v3.tick().code == sync_ns::Code::VersionMismatch);  // stays refused on this link
}

// A blob the server does not hold goes to its resolver (the engine's reply image reader): answered
// at once with a refusal, or later with put_blob or refuse_blob. One request awaiting an answer is
// enough: asked again meanwhile, the resolver is not called again. The window keeps the refusal (a
// code) until it asks again. A wire 2.0 window, which cannot read BlobRefused, gets the SyncError it
// always got.
void test_blob_resolver_answers_now_or_later() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "blob-resolve", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync srv(*store, channels.server_side());
    std::map<std::string, int> calls;
    srv.set_blob_resolver([&](const std::string& id) {
        ++calls[id];
        sync_ns::ServerSync::BlobResolution r;
        if (id == "now") r.refusal = "outside-project";
        else if (id != "unknown") r.later = true;
        return r;
    });
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(channels.window_side());
    pump(srv, win);

    CHECK(win.request_blob("now").is_ok());
    CHECK(win.request_blob("unknown").is_ok());
    CHECK(win.request_blob("later-ok").is_ok());
    CHECK(win.request_blob("later-no").is_ok());
    pump(srv, win);
    CHECK(win.blob_refusal("now") == std::optional<std::string>("outside-project"));
    CHECK(win.blob_refusal("unknown") == std::optional<std::string>("not-found"));
    CHECK(!win.blob_refusal("later-ok") && !win.get_blob("later-ok"));
    CHECK(srv.blobs_awaited() == 2);

    // Asked again while awaited: the resolver is not called again.
    CHECK(win.request_blob("later-ok").is_ok());
    pump(srv, win);
    CHECK(calls["later-ok"] == 1 && srv.blobs_awaited() == 2);

    // The later answers. A refusal for a blob no request awaits sends nothing.
    CHECK(srv.answer_blob("later-ok", bytes_of("PNG-bytes")).is_ok());
    CHECK(srv.answer_blob("never-asked", bytes_of("PNG-bytes")).is_ok());
    CHECK(srv.refuse_blob("later-no", "too-large").is_ok());
    CHECK(srv.refuse_blob("never-asked", "not-image").is_ok());
    pump(srv, win);
    CHECK(win.get_blob("later-ok") && str_of(*win.get_blob("later-ok")) == "PNG-bytes");
    CHECK(win.blob_refusal("later-no") == std::optional<std::string>("too-large"));
    CHECK(!win.blob_refusal("never-asked") && !win.get_blob("never-asked"));
    CHECK(srv.blobs_awaited() == 0);
    CHECK(srv.refuse_blob("later-no", "too-large").is_ok());  // answered once: nothing more is sent

    // An answer is not held: let go and asked for again, the resolver reads it again, and the window has what the file
    // is now.
    CHECK(!srv.holds_blob("later-ok"));
    CHECK(win.take_blob("later-ok") && !win.get_blob("later-ok") && !win.take_blob("later-ok"));
    CHECK(win.request_blob("later-ok").is_ok());
    pump(srv, win);
    CHECK(calls["later-ok"] == 2);
    CHECK(srv.answer_blob("later-ok", bytes_of("rewritten")).is_ok());
    pump(srv, win);
    CHECK(win.get_blob("later-ok") && str_of(*win.get_blob("later-ok")) == "rewritten");

    // A link lost before the answer: said, so that whoever wants it asks again. What was answered stays.
    CHECK(win.request_blob("later-no").is_ok());
    pump(srv, win);
    win.on_link_reconnected();
    CHECK(win.blob_refusal("later-no") == std::optional<std::string>("link-lost"));
    CHECK(win.get_blob("later-ok") && !win.blob_refusal("later-ok"));
    CHECK(srv.refuse_blob("later-no", "too-large").is_ok());
    pump(srv, win);

    // Asking again clears the old answer and asks the resolver again (the file may have changed).
    CHECK(win.request_blob("now").is_ok());
    CHECK(!win.blob_refusal("now"));
    pump(srv, win);
    CHECK(calls["now"] == 2);
    CHECK(win.blob_refusal("now") == std::optional<std::string>("outside-project"));

    // A wire 2.0 window: the SyncError, never a frame it cannot read.
    sync_ns::MemoryChannelPair old_link;
    sync_ns::ServerSync srv_old(*store, old_link.server_side());
    CHECK(srv_old.start().is_ok());
    sync_ns::WindowOptions old_opt;
    old_opt.version.wire_minor = 0;
    sync_ns::WindowSync old_win(old_link.window_side(), old_opt);
    pump(srv_old, old_win);
    CHECK(old_win.request_blob("missing").is_ok());
    CHECK(srv_old.tick().is_ok());
    const sync_ns::Status got = old_win.tick();
    CHECK(got.code == sync_ns::Code::NotFound && got.message.find("blob not found: missing") != std::string::npos);
    CHECK(!old_win.blob_refusal("missing"));
}

// The version of a window's build, for nexus_version: told after each hello to a server that takes it. A window that has
// none to tell, or a server of the wire before, goes on as it did.
void test_a_window_tells_its_version() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "version", store_ns::OpenOptions{}, store).is_ok());
    const auto told = [](const sync_ns::ServerSync& server) {
        const auto clients = server.connected_clients();
        CHECK(clients.size() == 1 && clients[0].id == "win-v");
        return clients.empty() ? std::string("none connected") : clients[0].app_version;
    };
    sync_ns::WindowOptions opt;
    opt.client_id = "win-v";
    opt.app_version = "2.0.1";
    {
        sync_ns::MemoryChannelPair link;
        sync_ns::ServerSync server(*store, link.server_side());
        CHECK(server.start().is_ok() && server.connected_clients().empty());
        sync_ns::WindowSync window(link.window_side(), opt);
        pump(server, window);
        CHECK(told(server) == "2.0.1");
        CHECK(window.send_hello(true).is_ok());     // another hello on the same link: told again
        CHECK(server.tick().is_ok() && told(server).empty());
        pump(server, window);
        CHECK(told(server) == "2.0.1" && window.last_error().is_ok());
    }
    {   // named as its commands are
        sync_ns::MemoryChannelPair link;
        sync_ns::ServerOptions named;
        named.public_name = [](const std::string& id, std::uint64_t epoch) {
            return "w" + std::to_string(id.size()) + (epoch != 0 ? "-e" : "");
        };
        sync_ns::ServerSync server(*store, link.server_side(), named);
        CHECK(server.start().is_ok());
        sync_ns::WindowSync window(link.window_side(), opt);
        pump(server, window);
        const auto clients = server.connected_clients();
        CHECK(clients.size() == 1 && clients[0].id == "w5-e" && clients[0].app_version == "2.0.1");
    }
    {   // an older window: its hello as it always was, and nothing after it
        sync_ns::MemoryChannelPair link;
        sync_ns::ServerSync server(*store, link.server_side());
        CHECK(server.start().is_ok());
        sync_ns::WindowOptions old = opt;
        old.version.wire_minor = 3;
        old.app_version.clear();
        sync_ns::WindowSync window(link.window_side(), old);
        pump(server, window);
        CHECK(window.ready() && told(server).empty());
    }
    {   // an older server, which would refuse the message: never sent it
        sync_ns::MemoryChannelPair link;
        sync_ns::ServerOptions before;
        before.version.wire_minor = 3;
        sync_ns::ServerSync server(*store, link.server_side(), before);
        CHECK(server.start().is_ok());
        sync_ns::WindowSync window(link.window_side(), opt);
        pump(server, window);
        CHECK(window.ready() && window.last_error().is_ok() && told(server).empty());
    }
    {   // words that are no version never reach an AI
        sync_ns::MemoryChannelPair link;
        sync_ns::ServerSync server(*store, link.server_side());
        CHECK(server.start().is_ok());
        sync_ns::WindowOptions odd = opt;
        odd.app_version = "2.0.1)\nserver: 9";
        sync_ns::WindowSync window(link.window_side(), odd);
        bool refused = false;
        for (int i = 0; i < 8; ++i) {
            (void)window.tick();
            refused = refused || !server.tick().is_ok();
        }
        CHECK(refused);
        for (const auto& client : server.connected_clients()) CHECK(client.app_version.empty());
    }
}

// A file the window sends the server (an attachment): in chunks, one at a time, each answered before the next goes;
// the receiver sees it whole, once, and answers now or later; a window can neither send past the bound nor make the
// server answer twice, and a server too old for it is never sent a frame it cannot read.
void test_upload_chunks_and_answers() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "upload", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync srv(*store, channels.server_side());
    std::vector<sync_ns::ServerSync::Upload> got;
    srv.set_upload_receiver([&](sync_ns::ServerSync::Upload up) {
        sync_ns::ServerSync::UploadDecision d;
        if (up.name == "refuse-now.txt") d.refusal = "bad-name";
        else d.later = true;
        got.push_back(std::move(up));
        return d;
    });
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(channels.window_side());
    pump(srv, win);

    // A small file: one chunk, taken later, placed.
    std::uint64_t small = 0;
    CHECK(win.send_upload("9", "shot.png", bytes_of("PNG-bytes"), &small).is_ok());
    pump(srv, win);
    CHECK(got.size() == 1 && got[0].session == "9" && got[0].name == "shot.png" && str_of(got[0].bytes) == "PNG-bytes");
    CHECK(srv.upload_awaited(got[0].id) && srv.uploads_awaited() == 1);
    CHECK(!win.upload_answer(small) && win.uploads_unanswered() == 1);
    CHECK(srv.place_upload(got[0].ticket, "incoming/0123456789abcdef01234567/shot.png").is_ok());
    pump(srv, win);
    auto answer = win.take_upload_answer(small);
    CHECK(answer && answer->placed && answer->text == "incoming/0123456789abcdef01234567/shot.png");
    CHECK(win.uploads_unanswered() == 0 && srv.uploads_awaited() == 0);
    // Answered once: a second answer, or one for an upload nobody sent, sends nothing.
    CHECK(srv.place_upload(got[0].ticket, "incoming/x/shot.png").is_ok());
    CHECK(srv.refuse_upload(4242, "unwritable").is_ok());
    pump(srv, win);
    CHECK(!win.upload_answer(small) && !win.upload_answer(4242));

    // A file of two and a half chunks: one chunk at a time, the next only after the server answered the last.
    std::string big(sync_ns::kUploadChunkBytes * 2 + sync_ns::kUploadChunkBytes / 2, 'b');
    big[0] = 'B';
    big[big.size() - 1] = 'E';
    std::uint64_t large = 0;
    CHECK(win.send_upload("9", "big.bin", bytes_of(big), &large).is_ok());
    std::vector<std::uint64_t> acked{win.upload_acked_bytes(large)};
    for (int i = 0; i < 40 && got.size() == 1; ++i) {
        CHECK(srv.tick().is_ok());
        CHECK(win.tick().is_ok());
        const auto at = win.upload_acked_bytes(large);
        if (acked.empty() || acked.back() != at) acked.push_back(at);
        CHECK(srv.uploads_arriving() <= 1);
    }
    CHECK(got.size() == 2 && str_of(got[1].bytes) == big);
    CHECK((acked == std::vector<std::uint64_t>{0, sync_ns::kUploadChunkBytes, 2 * sync_ns::kUploadChunkBytes}));
    CHECK(srv.uploads_arriving() == 0);
    CHECK(srv.refuse_upload(got[1].ticket, "unwritable No space left on device").is_ok());
    pump(srv, win);
    answer = win.take_upload_answer(large);
    CHECK(answer && !answer->placed && answer->text == "unwritable No space left on device");

    // Refused at once by the receiver; an empty file is an upload too.
    std::uint64_t now = 0, empty = 0;
    CHECK(win.send_upload("9", "refuse-now.txt", {}, &now).is_ok());
    CHECK(win.send_upload("9", "empty.txt", {}, &empty).is_ok());
    pump(srv, win);
    answer = win.take_upload_answer(now);
    CHECK(answer && !answer->placed && answer->text == "bad-name");
    CHECK(got.size() == 4 && got[3].name == "empty.txt" && got[3].bytes.empty());

    // Past the bound: refused by the window itself, nothing sent.
    std::uint64_t over = 0;
    const auto arriving = srv.uploads_arriving();
    CHECK(win.send_upload("9", "over.bin", store_ns::Bytes(sync_ns::kMaxUploadBytes + 1, 'o'), &over).is_ok());
    answer = win.take_upload_answer(over);
    CHECK(answer && !answer->placed && answer->text == "too-large");
    pump(srv, win);
    CHECK(got.size() == 4 && srv.uploads_arriving() == arriving);

    // A hostile window's chunks: a gap, a total past the bound, a chunk past its total, a changed name, and a chunk
    // for an upload whose answer is owed. Each is refused or ignored; none reaches the receiver, the link stays.
    auto chunk = [&](std::uint64_t id, const std::string& name, std::uint64_t total, std::uint64_t offset,
                     const std::string& data) {
        store_ns::Writer w;
        w.u64(id);
        w.str("9");
        w.str(name);
        w.u64(total);
        w.u64(offset);
        w.bytes(bytes_of(data));
        const auto frame = sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::UploadChunk,
                                                       w.out());
        channels.inject_window_to_server(sync_ns::kChannelBlob, frame);
    };
    chunk(9001, "gap.bin", 10, 4, "xxxx");
    chunk(9002, "huge.bin", sync_ns::kMaxUploadBytes + 1, 0, "x");
    chunk(9003, "past.bin", 2, 0, "xyz");
    chunk(9004, "a.bin", 4, 0, "ab");
    chunk(9004, "b.bin", 4, 2, "cd");
    chunk(got[3].id, "empty.txt", 0, 0, "");
    CHECK(srv.tick().is_ok());
    CHECK(got.size() == 4 && srv.uploads_arriving() == 0);
    CHECK(srv.upload_awaited(got[3].id));
    CHECK(win.tick().is_ok());

    // A link that ends before the answer: the upload has failed, and is not sent again on the next link.
    std::uint64_t cut = 0;
    CHECK(win.send_upload("9", "cut.txt", bytes_of("cut"), &cut).is_ok());
    win.on_link_reconnected();
    answer = win.take_upload_answer(cut);
    CHECK(answer && !answer->placed && answer->text == "link-lost");
    pump(srv, win);
    CHECK(win.uploads_unanswered() == 0);

    // A server of wire 2.1 takes no uploads: the window says so and never sends it the frame.
    sync_ns::MemoryChannelPair old_link;
    sync_ns::ServerOptions old_opt;
    old_opt.version.wire_minor = 1;
    sync_ns::ServerSync srv_old(*store, old_link.server_side(), old_opt);
    bool old_called = false;
    srv_old.set_upload_receiver([&](sync_ns::ServerSync::Upload) {
        old_called = true;
        return sync_ns::ServerSync::UploadDecision{};
    });
    CHECK(srv_old.start().is_ok());
    sync_ns::WindowSync to_old(old_link.window_side());
    std::uint64_t early = 0;
    CHECK(to_old.send_upload("9", "early.txt", bytes_of("e"), &early).is_ok());
    CHECK(!to_old.upload_answer(early));  // no server version known yet: it waits
    pump(srv_old, to_old);
    answer = to_old.take_upload_answer(early);
    CHECK(answer && !answer->placed && answer->text == "server-too-old");
    CHECK(!old_called && srv_old.uploads_arriving() == 0);
    CHECK(to_old.last_error().is_ok());
}

// A link that takes no write past a bound, as the UDP link takes none past its queue (core/link/link.h
// tx_queue_limit, 262,144 bytes): a file larger than the bound still arrives whole.
class BoundedTransport final : public sync_ns::ChannelTransport {
public:
    BoundedTransport(sync_ns::ChannelTransport& to, std::size_t limit) : to_(to), limit_(limit) {}
    sync_ns::Status send(const std::string& channel, const void* data, std::size_t len) override {
        if (len > limit_) return sync_ns::Status::make(sync_ns::Code::Busy, "write past the link's queue");
        return to_.send(channel, data, len);
    }
    sync_ns::Status receive(const std::string& channel, void* data, std::size_t capacity,
                            std::size_t& out_got) override {
        return to_.receive(channel, data, capacity, out_got);
    }

private:
    sync_ns::ChannelTransport& to_;
    std::size_t limit_;
};

void test_upload_fits_a_bounded_link() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "upload-bounded", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync srv(*store, channels.server_side());
    store_ns::Bytes got;
    srv.set_upload_receiver([&](sync_ns::ServerSync::Upload up) {
        got = std::move(up.bytes);
        sync_ns::ServerSync::UploadDecision d;
        d.refusal = "bad-name";
        return d;
    });
    CHECK(srv.start().is_ok());
    BoundedTransport link(channels.window_side(), 262144);
    sync_ns::WindowSync win(link);
    store_ns::Bytes file(1000003, 'f');
    file[262144] = 'x';
    std::uint64_t id = 0;
    CHECK(win.send_upload("9", "big.png", file, &id).is_ok());
    for (int i = 0; i < 40 && !win.upload_answer(id); ++i) pump(srv, win);
    CHECK(win.upload_answer(id) && got == file);
}

// A window's upload still in its receiver's job when the link ends, and a new window whose first upload has the same
// id: the old job's answer is not the new upload's (each is answered by its own ticket).
void test_late_upload_answer_never_reaches_a_later_window() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "upload-late", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync srv(*store, channels.server_side());
    std::vector<sync_ns::ServerSync::Upload> got;
    srv.set_upload_receiver([&](sync_ns::ServerSync::Upload up) {
        got.push_back(std::move(up));
        sync_ns::ServerSync::UploadDecision d;
        d.later = true;
        return d;
    });
    srv.set_active_connection(1);
    CHECK(srv.start().is_ok());
    std::uint64_t first = 0, second = 0;
    {
        sync_ns::WindowSync old_window(channels.window_side());
        CHECK(old_window.send_upload("9", "a.png", bytes_of("a"), &first).is_ok());
        pump(srv, old_window);
        CHECK(got.size() == 1);
    }
    srv.unbind_connection(1);
    srv.set_active_connection(2);
    for (const char* ch : {sync_ns::kChannelState, sync_ns::kChannelCmd, sync_ns::kChannelBlob}) {
        channels.drop_channel_queues(ch);
    }
    sync_ns::WindowSync win(channels.window_side());
    CHECK(win.send_upload("9", "b.png", bytes_of("b"), &second).is_ok());
    pump(srv, win);
    CHECK(got.size() == 2 && first == second && got[0].id == got[1].id && got[0].ticket != got[1].ticket);
    CHECK(srv.place_upload(got[0].ticket, "incoming/old/a.png").is_ok());
    pump(srv, win);
    CHECK(!win.upload_answer(second) && srv.upload_awaited(second));
    CHECK(srv.place_upload(got[1].ticket, "incoming/new/b.png").is_ok());
    pump(srv, win);
    const auto answer = win.take_upload_answer(second);
    CHECK(answer && answer->placed && answer->text == "incoming/new/b.png");
}

void test_functional_posix_or_win32_store_sync() {
    auto dir = std::filesystem::current_path() / "a10_sync_func_store";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    auto fs = store_ns::make_os_fs();
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(*fs, dir.string(), store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync srv(*store, channels.server_side());
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(channels.window_side());

    CHECK(store->transact([&](store_ns::Transaction& tx) {
        return tx.put("sessions", "s1", bytes_of("active"));
    }).is_ok());
    pump(srv, win);
    CHECK(win.applied_seq() == 1 && str_of(win.get("sessions", "s1")->value) == "active");

    srv.stop();
    CHECK(store->close().is_ok());
    std::filesystem::remove_all(dir);
}


void test_session_cursor_pending_waits() {
    using sync_ns::Activity;
    using sync_ns::CursorLook;
    using sync_ns::CursorState;
    using sync_ns::LinkPhase;

    sync_ns::PendingWaitLedger ledger;
    ledger.eager_notes_loaded = true;
    ledger.primary_sessions["stella"] = 1;
    ledger.open_sessions = {1, 2};

    auto idle_inputs = [](std::uint64_t sid) {
        sync_ns::SessionActivityInputs in;
        in.session_id = sid;
        in.ai = "stella";
        return in;
    };

    auto look_of = [&](const sync_ns::SessionActivityInputs& in,
                       LinkPhase ph = LinkPhase::Connected,
                       std::uint64_t heard_ms = 0) {
        return sync_ns::cursor_look(sync_ns::compute_cursor_state(ph, heard_ms, in, ledger, true));
    };

    // Baseline: stopped and waiting on nothing -> Idle (Grey)
    {
        auto s1 = idle_inputs(1);
        CHECK(sync_ns::compute_activity(s1, ledger) == Activity::Idle);
        CHECK(!sync_ns::has_pending_wait(s1, ledger));
        CHECK(look_of(s1) == CursorLook::Grey);
        CHECK(sync_ns::compute_active_agents(s1, Activity::Idle) == 0);
    }

    // 1. Live turn, starting/recovering driver, harness busy, child agents > 0
    {
        auto s = idle_inputs(1);
        s.open_turn = true;
        CHECK(sync_ns::compute_activity(s, ledger) == Activity::Busy);
        CHECK(look_of(s) == CursorLook::Pulse);
        s.child_agents = 2;
        CHECK(sync_ns::compute_active_agents(s, sync_ns::compute_activity(s, ledger)) == 3);

        s = idle_inputs(1);
        s.driver_starting = true;
        CHECK(sync_ns::compute_activity(s, ledger) == Activity::Busy);
        CHECK(look_of(s) == CursorLook::Pulse);

        s = idle_inputs(1);
        s.recovery_owed = true;
        CHECK(sync_ns::compute_activity(s, ledger) == Activity::Busy);
        CHECK(look_of(s) == CursorLook::Pulse);

        s = idle_inputs(1);
        s.harness_busy = true;
        CHECK(sync_ns::compute_activity(s, ledger) == Activity::Busy);
        CHECK(look_of(s) == CursorLook::Pulse);

        s = idle_inputs(1);
        s.child_agents = 1;
        CHECK(sync_ns::compute_activity(s, ledger) == Activity::Working);
        CHECK(look_of(s) == CursorLook::Pulse);
        CHECK(sync_ns::compute_active_agents(s, Activity::Working) == 1);
    }

    // 2. Queued prompts, saved continuations, deliverable wakeable bus messages
    {
        for (int which = 0; which < 3; ++which) {
            auto s = idle_inputs(1);
            if (which == 0) s.queued_prompts = true;
            else if (which == 1) s.queued_continuations = true;
            else s.queued_wakeable_bus = true;
            CHECK(sync_ns::compute_activity(s, ledger) == Activity::Busy);
            CHECK(look_of(s) == CursorLook::Pulse);
        }
    }

    // 3. Scheduled self-wake (every_ms == 0) and active wakeRetry + wakeSession fallback
    {
        auto s1 = idle_inputs(1);
        auto s2 = idle_inputs(2);
        // Periodic (every_ms > 0) without retry does not keep Grey busy.
        ledger.wakes.push_back({"wk-periodic", "stella", "stella", 0, 60000, false, false});
        CHECK(look_of(s1) == CursorLook::Grey);

        // One-shot self-wake targeting primary (session == 0) turns primary Pulse, leaves secondary Grey.
        ledger.wakes.push_back({"wk-self", "stella", "stella", 0, 0, false, false});
        CHECK(sync_ns::compute_activity(s1, ledger) == Activity::Working);
        CHECK(look_of(s1) == CursorLook::Pulse);
        CHECK(look_of(s2) == CursorLook::Grey);
        ledger.wakes.back().delivered = true;
        CHECK(look_of(s1) == CursorLook::Grey);

        // Self-wake targeting open secondary s2 keeps s2 Pulse, s1 Grey; closing s2 falls back to primary s1!
        ledger.wakes.push_back({"wk-sec", "stella", "stella", 2, 0, false, false});
        CHECK(look_of(s1) == CursorLook::Grey);
        CHECK(look_of(s2) == CursorLook::Pulse);
        ledger.open_sessions.erase(2);
        CHECK(look_of(s1) == CursorLook::Pulse);
        ledger.open_sessions.insert(2);
        ledger.wakes.back().delivered = true;

        // Active wakeRetry (e.g. Stella's queued benchmark retry) keeps primary Pulse until delivered.
        ledger.wakes.push_back({"wk-retry", "emma", "stella", 99, 5000, true, false});
        CHECK(look_of(s1) == CursorLook::Pulse);
        ledger.wakes.back().retry_pending = false;
        CHECK(look_of(s1) == CursorLook::Grey);
        ledger.wakes.clear();
    }

    // 4. Unreleased nexus_own declaration (immediate declare/release & secondary fallback)
    {
        auto s1 = idle_inputs(1);
        auto s2 = idle_inputs(2);
        ledger.ownerships.push_back({"own-1", "stella", 0, "inky-benchmark", false});
        CHECK(look_of(s1) == CursorLook::Pulse);
        CHECK(look_of(s2) == CursorLook::Grey);
        ledger.ownerships.back().released = true;
        CHECK(look_of(s1) == CursorLook::Grey);

        ledger.ownerships.push_back({"own-2", "stella", 2, "sub-bench", false});
        CHECK(look_of(s2) == CursorLook::Pulse);
        CHECK(look_of(s1) == CursorLook::Grey);
        ledger.open_sessions.erase(2);
        CHECK(look_of(s1) == CursorLook::Pulse);
        ledger.open_sessions.insert(2);
        ledger.ownerships.clear();
    }

    // 5. Running / uncollected nexus_ssh job & active /goal
    {
        auto s1 = idle_inputs(1);
        auto s2 = idle_inputs(2);
        ledger.ssh_jobs.push_back({"ssh-1", 1, false, false});
        CHECK(look_of(s1) == CursorLook::Pulse);
        CHECK(look_of(s2) == CursorLook::Grey);
        ledger.ssh_jobs.back().finished = true;  // finished, not yet collected -> still Pulse!
        CHECK(look_of(s1) == CursorLook::Pulse);
        ledger.ssh_jobs.back().collected = true;
        CHECK(look_of(s1) == CursorLook::Grey);
        ledger.ssh_jobs.clear();

        s1.goal = "run 60m ABBA benchmark";
        CHECK(look_of(s1) == CursorLook::Pulse);
        s1.goal.clear();
        CHECK(look_of(s1) == CursorLook::Grey);
    }

    // Exceptions: broken -> Red, credits_out -> Grey, as any stop (v1.0.80 withCredits), link lost -> Outline
    {
        auto s = idle_inputs(1);
        s.goal = "pending goal";
        s.crashed = true;
        CHECK(look_of(s) == CursorLook::Red);
        s.crashed = false;
        s.model_limit_pending = true;
        CHECK(look_of(s) == CursorLook::Red);

        // v1.0.44 (453d6804): passive /goal wait yields to Idle + Out of credits bubble when credits_out = true;
        // opening an active turn (open_turn) pulses blue immediately (`TryingIsBlue`) and hides the bubble.
        s.model_limit_pending = false;
        s.credits_out = true;
        const CursorState passive_out_cs = sync_ns::compute_cursor_state(LinkPhase::Connected, 0, s, ledger);
        CHECK(passive_out_cs == CursorState::Idle);
        CHECK(look_of(s) == CursorLook::Grey);
        CHECK(sync_ns::shows_out_of_credits(passive_out_cs, s.credits_out));

        s.open_turn = true;
        const CursorState trying_cs = sync_ns::compute_cursor_state(LinkPhase::Connected, 0, s, ledger);
        CHECK(trying_cs == CursorState::Busy);
        CHECK(look_of(s) == CursorLook::Pulse);
        CHECK(!sync_ns::shows_out_of_credits(trying_cs, s.credits_out));
        s.open_turn = false;

        s.goal.clear();
        const CursorState idle_out_cs = sync_ns::compute_cursor_state(LinkPhase::Connected, 0, s, ledger);
        CHECK(idle_out_cs == CursorState::Idle);
        CHECK(look_of(s) == CursorLook::Grey);
        CHECK(sync_ns::shows_out_of_credits(idle_out_cs, s.credits_out));

        s.credits_out = false;
        s.goal = "pending goal";
        // Quiet < kQuietMs stays Pulse; >= kQuietMs or Disconnected -> Lost (Outline)
        CHECK(look_of(s, LinkPhase::Connected, sync_ns::kQuietMs - 1) == CursorLook::Pulse);
        CHECK(sync_ns::compute_cursor_state(LinkPhase::Connected, sync_ns::kQuietMs, s, ledger) == CursorState::Lost);
        CHECK(look_of(s, LinkPhase::Connected, sync_ns::kQuietMs) == CursorLook::Outline);
        CHECK(look_of(s, LinkPhase::Failed, 0) == CursorLook::Outline);
    }
}

void test_cursor_only_publishes_changed_sessions() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "cursor-deltas", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::SessionCursorEngine engine(*store);
    CHECK(engine.open(false).is_ok());
    constexpr std::uint64_t tabs = 32;
    for (std::uint64_t sid = 1; sid <= tabs; ++sid) CHECK(engine.register_session("alpha", sid, sid == 1).is_ok());
    const auto before = store->seq();
    CHECK(engine.schedule_wake({"one", "alpha", "alpha", 7, 0, false, false}).is_ok());
    const auto changes = store->history(sync_ns::kKindSessionCursor, {}, before);
    CHECK(changes.size() == 1);
    CHECK(changes[0].key == "7");
    CHECK(engine.activity_for(7) == sync_ns::Activity::Working);
    const auto after = store->seq();
    CHECK(engine.declare_ownership({"two", "alpha", 7, "pending", false}).is_ok());
    CHECK(engine.mark_wake_delivered("one").is_ok());
    CHECK(store->history(sync_ns::kKindSessionCursor, {}, after).empty());
    sync_ns::SessionCursorEngine reopened(*store);
    CHECK(reopened.open(false).is_ok());
    CHECK(reopened.activity_for(7) == sync_ns::Activity::Working);
    CHECK(store->history(sync_ns::kKindSessionCursor, {}, after).empty());
    CHECK(reopened.release_ownership("two").is_ok());
    CHECK(reopened.activity_for(7) == sync_ns::Activity::Idle);
    CHECK(store->history(sync_ns::kKindSessionCursor, {}, after).size() == 1);
}

void test_functional_session_cursor_restart_handover_and_sync() {
    auto dir = std::filesystem::current_path() / "a10_sync_func_cursor";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    auto fs = store_ns::make_os_fs();
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(*fs, dir.string(), store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair channels;
    auto srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    CHECK(srv->start().is_ok());
    auto win = std::make_unique<sync_ns::WindowSync>(channels.window_side());

    auto engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(false).is_ok());
    CHECK(engine->eager_notes_loaded());
    CHECK(engine->register_session("stella", 1, true).is_ok());
    CHECK(engine->register_session("stella", 2, false).is_ok());
    CHECK(engine->register_session("stella", 10, false).is_ok());
    CHECK(engine->register_session("another-ai", 11, true).is_ok());

    const auto stella_ids = [&] {
        std::vector<std::uint64_t> ids;
        for (const auto& row : sync_ns::read_replicated_live_sessions(*win, "stella")) {
            CHECK(row.ai == "stella");
            ids.push_back(row.session_id);
        }
        return ids;
    };
    const std::vector<std::uint64_t> creation_order{10, 2, 1};
    pump(*srv, *win);
    CHECK(stella_ids() == creation_order);
    CHECK(sync_ns::read_replicated_live_sessions(*win, "missing").empty());
    CHECK(store->transact([](store_ns::Transaction& tx) {
        auto put = tx.put(sync_ns::kKindSessionCursor, "20", {1});
        if (!put.is_ok()) return put;
        return tx.put(sync_ns::kKindSessionCursor, "21",
                      sync_ns::encode_session_cursor_record({22, "stella"}));
    }).is_ok());
    pump(*srv, *win);
    CHECK(stella_ids() == creation_order);
    CHECK(engine->close_session(2).is_ok());
    pump(*srv, *win);
    CHECK(stella_ids() == (std::vector<std::uint64_t>{10, 1}));
    CHECK(engine->register_session("stella", 2, false).is_ok());
    pump(*srv, *win);
    CHECK(stella_ids() == creation_order);

    pump(*srv, *win);
    CHECK(sync_ns::cursor_look(sync_ns::replicated_cursor_of(*win, 1, sync_ns::LinkPhase::Connected, 0)) ==
          sync_ns::CursorLook::Grey);

    // Immediate declare / release updates replicated cursor cleanly.
    CHECK(engine->declare_ownership({"own-inky", "stella", 0, "inky benchmark", false}).is_ok());
    pump(*srv, *win);
    CHECK(sync_ns::cursor_look(sync_ns::replicated_cursor_of(*win, 1, sync_ns::LinkPhase::Connected, 0)) ==
          sync_ns::CursorLook::Pulse);
    CHECK(stella_ids() == creation_order);
    CHECK(engine->release_ownership("own-inky").is_ok());
    pump(*srv, *win);
    CHECK(sync_ns::cursor_look(sync_ns::replicated_cursor_of(*win, 1, sync_ns::LinkPhase::Connected, 0)) ==
          sync_ns::CursorLook::Grey);

    // Stella's repro: self-wake + wakeRetry + nexus_own + ssh job + /goal + queued continuation.
    sync_ns::SessionActivityInputs s1;
    s1.session_id = 1;
    s1.ai = "stella";
    s1.open_turn = true;
    s1.queued_continuations = true;
    s1.goal = "run inky wide benchmark";
    CHECK(engine->set_session_state(s1).is_ok());
    CHECK(engine->schedule_wake({"wk-stella", "stella", "stella", 0, 0, true, false}).is_ok());
    CHECK(engine->declare_ownership({"own-bench", "stella", 0, "inky", false}).is_ok());
    CHECK(engine->start_ssh_job({"ssh-bench", 1, false, false}).is_ok());
    pump(*srv, *win);
    CHECK(sync_ns::cursor_look(sync_ns::replicated_cursor_of(*win, 1, sync_ns::LinkPhase::Connected, 0)) ==
          sync_ns::CursorLook::Pulse);

    // Live Engine swap handover preserves Pulse seamlessly with zero Grey gap.
    store_ns::Bytes eng_ho, srv_ho, win_ho;
    CHECK(engine->save_handover(eng_ho).is_ok());
    CHECK(srv->save_handover(srv_ho).is_ok());
    CHECK(win->save_handover(win_ho).is_ok());
    {
        store_ns::Bytes bad = eng_ho;
        bad[bad.size() / 2] ^= 0x33u;
        sync_ns::SessionCursorEngine bad_eng(*store);
        CHECK(bad_eng.restore_handover(bad).code == sync_ns::Code::Failed);
    }
    srv->stop();
    engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->restore_handover(eng_ho).is_ok());
    srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    CHECK(srv->restore_handover(srv_ho).is_ok());
    CHECK(srv->start().is_ok());
    win = std::make_unique<sync_ns::WindowSync>(channels.window_side());
    CHECK(win->restore_handover(win_ho).is_ok());
    pump(*srv, *win);
    CHECK(sync_ns::cursor_look(sync_ns::replicated_cursor_of(*win, 1, sync_ns::LinkPhase::Connected, 0)) ==
          sync_ns::CursorLook::Pulse);

    // Full server + Store restart (ephemeral open_turn cleared, durable waits eagerly loaded BEFORE any tool call!).
    srv->stop();
    engine.reset();
    srv.reset();
    CHECK(store->close().is_ok());
    store.reset();

    CHECK(store_ns::Store::open(*fs, dir.string(), store_ns::OpenOptions{}, store).is_ok());
    engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(true).is_ok());
    CHECK(engine->eager_notes_loaded());
    // Right at startup before any new tool call, primary cursor MUST still be Pulse!
    CHECK(sync_ns::cursor_look(engine->cursor_for(1, sync_ns::LinkPhase::Connected, 0)) ==
          sync_ns::CursorLook::Pulse);
    srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    CHECK(srv->start().is_ok());
    win->on_link_reconnected();
    pump(*srv, *win);
    CHECK(stella_ids() == creation_order);
    CHECK(sync_ns::cursor_look(sync_ns::replicated_cursor_of(*win, 1, sync_ns::LinkPhase::Connected, 0)) ==
          sync_ns::CursorLook::Pulse);

    // Clearing conditions one by one keeps Pulse until the very last pending item clears!
    s1.open_turn = false;
    s1.queued_continuations = false;
    CHECK(engine->set_session_state(s1).is_ok());
    CHECK(sync_ns::cursor_look(engine->cursor_for(1, sync_ns::LinkPhase::Connected, 0)) == sync_ns::CursorLook::Pulse);

    CHECK(engine->release_ownership("own-bench").is_ok());
    CHECK(sync_ns::cursor_look(engine->cursor_for(1, sync_ns::LinkPhase::Connected, 0)) == sync_ns::CursorLook::Pulse);

    CHECK(engine->finish_ssh_job("ssh-bench").is_ok());
    CHECK(sync_ns::cursor_look(engine->cursor_for(1, sync_ns::LinkPhase::Connected, 0)) == sync_ns::CursorLook::Pulse);
    CHECK(engine->collect_ssh_job("ssh-bench").is_ok());
    CHECK(sync_ns::cursor_look(engine->cursor_for(1, sync_ns::LinkPhase::Connected, 0)) == sync_ns::CursorLook::Pulse);

    CHECK(engine->mark_wake_delivered("wk-stella").is_ok());
    // Still has active /goal -> STILL Pulse!
    CHECK(sync_ns::cursor_look(engine->cursor_for(1, sync_ns::LinkPhase::Connected, 0)) == sync_ns::CursorLook::Pulse);

    // Now clear /goal -> every condition is false -> Grey!
    s1.goal.clear();
    CHECK(engine->set_session_state(s1).is_ok());
    pump(*srv, *win);
    CHECK(sync_ns::cursor_look(engine->cursor_for(1, sync_ns::LinkPhase::Connected, 0)) == sync_ns::CursorLook::Grey);
    CHECK(sync_ns::cursor_look(sync_ns::replicated_cursor_of(*win, 1, sync_ns::LinkPhase::Connected, 0)) ==
          sync_ns::CursorLook::Grey);

    srv->stop();
    CHECK(store->close().is_ok());
    std::filesystem::remove_all(dir);
}

// The server config's dashboard lines, by v1.0.80's rules (src/config.cpp, src/server/home.cpp, src/sync/dashboards.cpp).
void test_config_dashboards() {
    std::string text = "# the server's settings\r\n"
                       "machine studio\n"
                       "dashboard https://sprint.example.test/board Sprint\n"
                       "\n"
                       "dashboard id=fleet-view   http://fleet.example.test:8080/  Fleet and hosts  \n"
                       "dashboard ftp://bad.example.test Nope\n"
                       "dashboard https:///nohost Nope\n"
                       "dashboard https://dup.example.test Sprint\n"
                       "dashboard id=fleet-view https://other.example.test Other\n"
                       "dashboard id= https://x.example.test X\n"
                       "dashboard https://onlyurl.example.test\n"
                       "dashboard\n";
    std::vector<std::string> problems;
    auto list = sync_ns::parse_config_dashboards(text, "config", &problems);
    CHECK(list.size() == 2u);
    CHECK(list[0] == (sync_ns::Dashboard{"Sprint", "https://sprint.example.test/board", ""}));
    CHECK(list[1] == (sync_ns::Dashboard{"Fleet and hosts", "http://fleet.example.test:8080/", "fleet-view"}));
    CHECK(problems.size() == 7u);
    CHECK(problems.size() == 7u && problems[0].rfind("config line 6: ", 0) == 0);

    // v1's bound: 16 dashboards; the 17th is left out and named.
    std::string many;
    for (int i = 0; i < 17; ++i) many += "dashboard https://d" + std::to_string(i) + ".example.test D" + std::to_string(i) + "\n";
    problems.clear();
    list = sync_ns::parse_config_dashboards(many, "config", &problems);
    CHECK(list.size() == sync_ns::kDashboardsMax && problems.size() == 1u);

    // The record round-trips, and refuses what a window cannot show.
    std::vector<sync_ns::Dashboard> back;
    CHECK(sync_ns::decode_dashboards_record(sync_ns::encode_dashboards_record(list), back) && back == list);
    CHECK(!sync_ns::decode_dashboards_record(
        sync_ns::encode_dashboards_record({{"Bad", "javascript:alert(1)", ""}}), back));
    list.push_back({"D16", "https://d16.example.test", ""});
    CHECK(!sync_ns::decode_dashboards_record(sync_ns::encode_dashboards_record(list), back));
    const auto one = sync_ns::encode_dashboards_record({{"Sprint", "https://sprint.example.test", ""}});
    for (std::size_t cut = 0; cut < one.size(); ++cut) {
        CHECK(!sync_ns::decode_dashboards_record(store_ns::ByteSpan(one.data(), cut), back));
    }
}

void test_session_meter_replication() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "meter-db", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::SessionCursorEngine engine(*store);
    CHECK(engine.open().is_ok());
    CHECK(engine.register_session("emma", 77, true).is_ok());

    sync_ns::SessionMeter meter;
    meter.session_id = 77;
    meter.harness = "antigravity";
    meter.account = "glenn@example.com";
    meter.model = "gemini-4-carbon";
    meter.context_used = 42000;
    meter.context_size = 1000000;
    meter.input_tokens = 150000;
    meter.output_tokens = 18500;
    meter.cached_read_tokens = 92000;
    meter.cached_write_tokens = 4000;
    meter.quota_windows.push_back(sync_ns::QuotaWindow{"Cloud Code", 84, 3600});
    meter.quota_windows.push_back(sync_ns::QuotaWindow{"G1", 62, 1800});
    CHECK(engine.set_session_meter(meter).is_ok());

    sync_ns::MemoryChannelPair ch;
    sync_ns::ServerSync srv(*store, ch.server_side());
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(ch.window_side());
    CHECK(win.send_hello().is_ok());
    pump(srv, win);

    auto rep = sync_ns::read_replicated_session_meter(win, 77);
    CHECK(rep.has_value());
    CHECK(rep->harness == "antigravity");
    CHECK(rep->context_used == 42000 && rep->context_size == 1000000);
    CHECK(rep->input_tokens == 150000 && rep->output_tokens == 18500);
    CHECK(rep->total_cached_tokens() == 96000);
    CHECK(rep->quota_windows.size() == 2 && rep->quota_windows[0].label == "Cloud Code");
    CHECK(rep->quota_windows[1].remaining_percent == 62);

    // No usage known: the meter goes, from the store, memory and the window (v1 erases an empty
    // SessionUsage, src/sync/hub.cpp:3312). Clearing what is not there is no error.
    CHECK(engine.clear_session_meter(77).is_ok());
    CHECK(!engine.meter_for(77).has_value());
    CHECK(!store->get(sync_ns::kKindSessionMeter, "77").has_value());
    CHECK(engine.clear_session_meter(77).is_ok());
    pump(srv, win);
    CHECK(!sync_ns::read_replicated_session_meter(win, 77).has_value());

    // A closed session's meter and info go too (v1 Hub drops a closed session, src/sync/hub.cpp:719).
    CHECK(engine.set_session_meter(meter).is_ok());
    {
        sync_ns::SessionInfoRecord info;
        info.session_id = 77;
        info.ai = "emma";
        info.harness = "antigravity";
        CHECK(store->transact([&](store_ns::Transaction& tx) {
            const auto put = tx.put(sync_ns::kKindSessionInfo, "77", sync_ns::encode_session_info_record(info));
            if (!put.is_ok()) return put;
            const auto goal = tx.put(sync_ns::kKindSessionGoal, "77",
                                     sync_ns::encode_session_goal_record({77, "ship it"}));
            if (!goal.is_ok()) return goal;
            const auto compacting = tx.put(sync_ns::kKindSessionCompacting, "77", sync_ns::encode_session_compacting_record(77));
            if (!compacting.is_ok()) return compacting;
            return tx.put(sync_ns::kKindSessionCredits, "77",
                          sync_ns::encode_session_credits_record({77, true, 1800000000u, "main"}));
        }).is_ok());
    }
    CHECK(store->get(sync_ns::kKindSessionMeter, "77").has_value());
    CHECK(engine.close_session(77).is_ok());
    CHECK(!store->get(sync_ns::kKindSessionInfo, "77").has_value());
    CHECK(!store->get(sync_ns::kKindSessionCredits, "77").has_value());
    CHECK(!store->get(sync_ns::kKindSessionGoal, "77").has_value());
    {
        sync_ns::SessionGoalRecord goal;
        auto bytes = sync_ns::encode_session_goal_record({77, "ship it"});
        CHECK(sync_ns::decode_session_goal_record(bytes, goal) && goal == (sync_ns::SessionGoalRecord{77, "ship it"}));
        bytes.push_back(0u);
        CHECK(!sync_ns::decode_session_goal_record(bytes, goal));
        bytes.resize(bytes.size() - 2);
        CHECK(!sync_ns::decode_session_goal_record(bytes, goal));
        CHECK(!sync_ns::decode_session_goal_record(sync_ns::encode_session_goal_record({77, ""}), goal));
        CHECK(!sync_ns::decode_session_goal_record(sync_ns::encode_session_goal_record({0, "ship it"}), goal));
    }
    CHECK(!store->get(sync_ns::kKindSessionCompacting, "77").has_value());
    CHECK(!engine.meter_for(77).has_value());
    CHECK(!store->get(sync_ns::kKindSessionMeter, "77").has_value());
    pump(srv, win);
    CHECK(!sync_ns::read_replicated_session_meter(win, 77).has_value());
    srv.stop();
}

}  // namespace

void test_r243_seal_before_command_and_r245_knight_rider_cap() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "r243", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair ch;
    sync_ns::ServerSync srv(*store, ch.server_side());
    CHECK(srv.start().is_ok());

    sync_ns::SessionCursorEngine cur(*store);
    CHECK(cur.open(false).is_ok());
    CHECK(cur.register_session("emma", 7, true).is_ok());

    sync_ns::SessionActivityInputs in;
    in.session_id = 7;
    in.ai = "emma";
    in.open_turn = true;
    in.child_agents = 19;  // 20 total active agents -> exceeds 1/2 row width on narrow row!
    CHECK(cur.set_session_state(in).is_ok());

    sync_ns::SessionTranscriptSequencer seq(*store);
    CHECK(seq.append_streaming_ai(7, 100, "Growing streaming chunk ").is_ok());
    CHECK(seq.seal_growing_text_before_command(7, "/usage: 12k tokens").is_ok());
    CHECK(seq.append_streaming_ai(7, 100, "Continuation below notice").is_ok());

    sync_ns::WindowSync win(ch.window_side());
    pump(srv, win);

    std::uint32_t entry_cnt = 0;
    CHECK(sync_ns::verify_replicated_r243_sealed(win, 7, &entry_cnt));
    CHECK(entry_cnt == 3u);
    const auto entries = seq.entries_for(7);
    CHECK(entries.size() == 3u);
    CHECK(entries[0].kind == sync_ns::SyncedTranscriptKind::Ai && entries[0].sealed && !entries[0].continues);
    CHECK(entries[1].kind == sync_ns::SyncedTranscriptKind::CommandNotice && entries[1].sealed);
    CHECK(entries[0].entry_seq < entries[1].entry_seq);
    CHECK(entries[2].kind == sync_ns::SyncedTranscriptKind::Ai && !entries[2].sealed && entries[2].continues);
    CHECK(entries[1].entry_seq < entries[2].entry_seq);

    // R245: 20 active agents on a 200pt row (half_row = 100pt) -> capped at <= 100pt with overflow!
    sync_ns::CursorState cstate = sync_ns::CursorState::None;
    const auto cap = sync_ns::replicated_knight_rider_cap(win, 7, sync_ns::LinkPhase::Connected, 0, 200.0f, &cstate);
    CHECK(sync_ns::cursor_look(cstate) == sync_ns::CursorLook::Pulse);
    CHECK(cap.requested_agents == 20u);
    CHECK(cap.clipped);
    CHECK(cap.rendered_lamps < 20u && cap.rendered_lamps >= 1u);
    CHECK(cap.rendered_lamps + cap.overflow_agents == 20u);
    CHECK(cap.bar_width_pt <= 100.0f);

    // Protocol ceiling: child_agents = UINT32_MAX must clamp to kMaxChildAgents (no u32 wrap to 0!).
    in.child_agents = UINT32_MAX;
    in.open_turn = true;
    CHECK(cur.set_session_state(in).is_ok());
    const auto rec_max = cur.record_for(7);
    CHECK(rec_max.has_value());
    CHECK(rec_max->active_agents == sync_ns::kMaxChildAgents + 1u);
    pump(srv, win);
    std::uint32_t rep_active = 0;
    CHECK(sync_ns::replicated_cursor_of(win, 7, sync_ns::LinkPhase::Connected, 0, &rep_active) ==
          sync_ns::CursorState::Busy);
    CHECK(rep_active == sync_ns::kMaxChildAgents + 1u);
    const auto cap_max = sync_ns::replicated_knight_rider_cap(win, 7, sync_ns::LinkPhase::Connected, 0, 200.0f);
    CHECK(cap_max.requested_agents == sync_ns::kMaxChildAgents + 1u);

    in.open_turn = false;
    in.child_agents = sync_ns::kMaxChildAgents + 500u;
    CHECK(cur.set_session_state(in).is_ok());
    CHECK(cur.record_for(7)->active_agents == sync_ns::kMaxChildAgents);

    srv.stop();
    CHECK(store->close().is_ok());
}

void test_v1_0_43_trying_is_blue_and_sibling_account_credits_clear() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "v143", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::SessionCursorEngine cur(*store);
    CHECK(cur.open(false).is_ok());
    CHECK(cur.register_session("emma", 10, true).is_ok());
    CHECK(cur.register_session("rowan", 20, true).is_ok());

    sync_ns::SessionActivityInputs s10;
    s10.session_id = 10;
    s10.ai = "emma";
    s10.account = "shared-acct";
    s10.credits_out = true;
    s10.open_turn = true; // trying while credits_out!
    CHECK(cur.set_session_state(s10).is_ok());
    // Frame 1 TryingIsBlue: cursor is Busy (Pulse), shows_out_of_credits is false, friend_raw_credits_out stays true!
    const auto cs10 = cur.cursor_for(10, sync_ns::LinkPhase::Connected, 0);
    CHECK(cs10 == sync_ns::CursorState::Busy);
    CHECK(sync_ns::cursor_look(cs10) == sync_ns::CursorLook::Pulse);
    CHECK(!sync_ns::shows_out_of_credits(cs10, true));
    CHECK(cur.friend_raw_credits_out("emma"));

    sync_ns::SessionActivityInputs s20;
    s20.session_id = 20;
    s20.ai = "rowan";
    s20.account = "shared-acct";
    s20.credits_out = true;
    CHECK(cur.set_session_state(s20).is_ok());
    CHECK(cur.cursor_for(20, sync_ns::LinkPhase::Connected, 0) == sync_ns::CursorState::Idle);

    // NeverOutWithCredits: clearing account clears BOTH sibling sessions 10 and 20!
    CHECK(cur.clear_account_credits_out("shared-acct").is_ok());
    CHECK(!cur.friend_raw_credits_out("emma"));
    CHECK(!cur.friend_raw_credits_out("rowan"));
    CHECK(cur.cursor_for(20, sync_ns::LinkPhase::Connected, 0) == sync_ns::CursorState::Idle);
    CHECK(store->close().is_ok());
}


void test_v1_0_44_passive_waits_out_of_credits_book_and_agents_sync() {
    CHECK(sync_ns::kDefaultMaxSubagents == 1024u);
    CHECK(sync_ns::kMostMaxSubagents == 1024u);
    CHECK(sync_ns::kMuseMostCapacity == 64u);
    CHECK(sync_ns::kMaxChildLabels == 1024u);

    auto dir = std::filesystem::current_path() / "a10_sync_v1044";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    auto fs = store_ns::make_os_fs();
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(*fs, dir.string(), store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair ch;
    auto srv = std::make_unique<sync_ns::ServerSync>(*store, ch.server_side());
    CHECK(srv->start().is_ok());
    auto win = std::make_unique<sync_ns::WindowSync>(ch.window_side());

    auto pump = [&]() {
        for (int i = 0; i < 6; ++i) {
            CHECK(win->tick().is_ok());
            CHECK(srv->tick().is_ok());
            CHECK(win->tick().is_ok());
        }
    };

    auto engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(false).is_ok());
    CHECK(engine->register_session("alpha", 1, true).is_ok());

    // 1. Passive session waits (self-wake, wake_retry, nexus_own, ssh_job, /goal) pulse blue when credits are healthy.
    sync_ns::SessionActivityInputs s1;
    s1.session_id = 1;
    s1.ai = "alpha";
    s1.account = "acct-1";
    s1.goal = "run soak";
    CHECK(engine->set_session_state(s1).is_ok());
    CHECK(engine->schedule_wake({"wk-1", "alpha", "alpha", 0, 0, true, false}).is_ok());
    CHECK(engine->declare_ownership({"own-1", "alpha", 0, "bench", false}).is_ok());
    CHECK(engine->start_ssh_job({"ssh-1", 1, false, false}).is_ok());
    pump();

    std::uint32_t active_n = 99;
    CHECK(sync_ns::replicated_cursor_of(*win, 1, sync_ns::LinkPhase::Connected, 0, &active_n) ==
          sync_ns::CursorState::Working);
    CHECK(active_n == 1u);

    // 2. Out of credits via CreditsBook: ALL passive waits yield immediately to Idle + None + Out of credits bubble,
    // with active_agents == 0 and raw friend credits true.
    constexpr std::uint64_t kReset = 1796090400ull;
    CHECK(engine->set_account_credits_out("acct-1", kReset).is_ok());
    CHECK(engine->account_credits_until("acct-1") == kReset);
    pump();
    const auto rec_out = sync_ns::read_replicated_session_cursor(*win, 1);
    CHECK(rec_out.has_value() && rec_out->activity == sync_ns::Activity::Idle && rec_out->active_agents == 0u &&
          rec_out->credits_out);
    const auto cs_out = sync_ns::replicated_cursor_of(*win, 1, sync_ns::LinkPhase::Connected, 0, &active_n);
    CHECK(cs_out == sync_ns::CursorState::Idle && active_n == 0u);
    CHECK(sync_ns::shows_out_of_credits(cs_out, true));
    CHECK(engine->friend_raw_credits_out("alpha"));

    // 3. Trying a prompt (open_turn = true) pulses blue immediately (`TryingIsBlue`), then returns to Out of credits
    // on turn finish despite passive waits remaining!
    s1.open_turn = true;
    CHECK(engine->set_session_state(s1).is_ok());
    pump();
    const auto cs_try = sync_ns::replicated_cursor_of(*win, 1, sync_ns::LinkPhase::Connected, 0);
    CHECK(cs_try == sync_ns::CursorState::Busy);
    CHECK(!sync_ns::shows_out_of_credits(cs_try, true));

    s1.open_turn = false;
    s1.credits_out = false;  // Even if /clear-like state update clears flag locally, CreditsBook preserves Out of credits!
    CHECK(engine->set_session_state(s1).is_ok());
    pump();
    CHECK(sync_ns::replicated_cursor_of(*win, 1, sync_ns::LinkPhase::Connected, 0) == sync_ns::CursorState::Idle);
    CHECK(sync_ns::shows_out_of_credits(sync_ns::CursorState::Idle, true));

    // 4. Child agent model/effort replication up to kMaxChildLabels=1024 and overflow past 1024 (`child_count = 1050`).
    sync_ns::SessionAgentsRecord agents;
    agents.session_id = 1;
    agents.harness = "antigravity";
    agents.parent_model = "gemini-4-neon";
    agents.parent_effort = "high";
    agents.total_agents = 1051u;
    agents.child_count = 1050u;
    agents.children.reserve(1050u);
    for (int i = 0; i < 1050; ++i) {
        agents.children.push_back({"worker-" + std::to_string(i), "gemini-4-hydrogen", "high"});
    }
    CHECK(engine->set_session_agents(agents).is_ok());
    pump();
    const auto rep_agents = sync_ns::read_replicated_session_agents(*win, 1);
    CHECK(rep_agents.has_value());
    CHECK(rep_agents->total_agents == 1051u);
    CHECK(rep_agents->child_count == 1050u);
    CHECK(rep_agents->children.size() == sync_ns::kMaxChildLabels);
    CHECK(rep_agents->children[0].model == "gemini-4-hydrogen" && rep_agents->children[0].effort == "high");

    // 5. Swap handover preserves CreditsBook + SessionAgentsRecord even if snapshot session lacked credits_out!
    store_ns::Bytes eng_ho, srv_ho, win_ho;
    CHECK(engine->save_handover(eng_ho).is_ok());
    CHECK(srv->save_handover(srv_ho).is_ok());
    CHECK(win->save_handover(win_ho).is_ok());
    srv->stop();
    engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->restore_handover(eng_ho).is_ok());
    CHECK(engine->account_credits_until("acct-1") == kReset);
    CHECK(engine->cursor_for(1, sync_ns::LinkPhase::Connected, 0) == sync_ns::CursorState::Idle);
    CHECK(engine->agents_for(1).has_value() && engine->agents_for(1)->child_count == 1050u);
    srv = std::make_unique<sync_ns::ServerSync>(*store, ch.server_side());
    CHECK(srv->restore_handover(srv_ho).is_ok() && srv->start().is_ok());
    win = std::make_unique<sync_ns::WindowSync>(ch.window_side());
    CHECK(win->restore_handover(win_ho).is_ok());
    pump();

    // 6. Cold restart after /clear (open(true)) restores CreditsBook and keeps passive waits at Out of credits.
    srv->stop();
    engine.reset();
    srv.reset();
    CHECK(store->close().is_ok());
    store.reset();

    CHECK(store_ns::Store::open(*fs, dir.string(), store_ns::OpenOptions{}, store).is_ok());
    engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(true).is_ok());
    CHECK(engine->account_credits_until("acct-1") == kReset);
    CHECK(engine->cursor_for(1, sync_ns::LinkPhase::Connected, 0) == sync_ns::CursorState::Idle);
    CHECK(engine->agents_for(1).has_value() && engine->agents_for(1)->child_count == 0u);

    // 7. Clearing CreditsBook via clear_account_credits_out resumes Working (Pulse) for remaining passive waits!
    CHECK(engine->clear_account_credits_out("acct-1").is_ok());
    CHECK(!engine->account_credits_until("acct-1").has_value());
    CHECK(engine->cursor_for(1, sync_ns::LinkPhase::Connected, 0) == sync_ns::CursorState::Working);

    CHECK(store->close().is_ok());
    std::filesystem::remove_all(dir);
}

void test_evicted_command_ack_spillover_and_refusal() {
    auto bytes_of = [](std::string_view s) {
        return store_ns::Bytes(reinterpret_cast<const std::uint8_t*>(s.data()),
                               reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
    };
    auto raw_cmd_frame = [&](const std::string& client_id, std::uint64_t seq, const std::string& name,
                             std::string_view payload) {
        store_ns::Writer w;
        w.str(client_id);
        w.u64(seq);
        w.str(name);
        w.bytes(store_ns::ByteSpan(reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()));
        return sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::Command, w.out());
    };
    auto read_ack = [&](sync_ns::ChannelTransport& win_side) -> sync_ns::CommandResult {
        std::vector<std::uint8_t> buf;
        std::uint8_t tmp[4096];
        std::size_t got = 0;
        CHECK(win_side.receive(sync_ns::kChannelCmd, tmp, sizeof(tmp), got).is_ok());
        CHECK(got > 0);
        buf.assign(tmp, tmp + got);
        sync_ns::wire::FrameHeader hdr;
        store_ns::Bytes body;
        bool ok_f = false;
        CHECK(sync_ns::wire::pop_frame(buf, hdr, body, ok_f).is_ok());
        CHECK(ok_f && hdr.type == sync_ns::wire::MsgType::CommandAck);
        store_ns::Reader r(body);
        (void)r.str();
        sync_ns::CommandResult out;
        out.cmd_seq = r.u64();
        out.accepted = r.u8() != 0;
        out.code = r.u32();
        out.payload = r.bytes();
        if (r.ok() && !r.done()) (void)r.u64();  // a wire-2 ack ends with the client epoch
        CHECK(r.ok() && r.done());
        return out;
    };

    // Case A: max_cmd_history_per_client = 1 with spillover enabled + handover -> replays exact "P1"!
    {
        store_ns::MemFs fs;
        std::unique_ptr<store_ns::Store> store;
        CHECK(store_ns::Store::open(fs, "spot4a", store_ns::OpenOptions{}, store).is_ok());

        sync_ns::MemoryChannelPair ch;
        sync_ns::ServerOptions sopts;
        sopts.max_cmd_history_per_client = 1;
        auto srv1 = std::make_unique<sync_ns::ServerSync>(*store, ch.server_side(), sopts);
        srv1->set_command_handler([&](const sync_ns::SyncCommand& c, store_ns::Transaction&, sync_ns::CommandResult& r) {
            r.cmd_seq = c.cmd_seq;
            r.accepted = true;
            r.code = 0;
            r.payload = (c.cmd_seq == 1) ? bytes_of("P1") : bytes_of("P2");
            return store_ns::Status::ok();
        });
        CHECK(srv1->start().is_ok());

        auto c1 = raw_cmd_frame("win-spot4", 1, "op", "in1");
        auto c2 = raw_cmd_frame("win-spot4", 2, "op", "in2");
        ch.inject_window_to_server(sync_ns::kChannelCmd, c1);
        CHECK(srv1->tick().is_ok());
        auto ack1 = read_ack(ch.window_side());
        CHECK(ack1.accepted && ack1.payload == bytes_of("P1"));

        ch.inject_window_to_server(sync_ns::kChannelCmd, c2);
        CHECK(srv1->tick().is_ok());
        auto ack2 = read_ack(ch.window_side());
        CHECK(ack2.accepted && ack2.payload == bytes_of("P2"));

        store_ns::Bytes ho;
        CHECK(srv1->save_handover(ho).is_ok());
        srv1->stop();
        srv1.reset();

        auto srv2 = std::make_unique<sync_ns::ServerSync>(*store, ch.server_side(), sopts);
        CHECK(srv2->restore_handover(ho).is_ok());
        CHECK(srv2->start().is_ok());

        ch.inject_window_to_server(sync_ns::kChannelCmd, c1);
        CHECK(srv2->tick().is_ok());
        auto retry1 = read_ack(ch.window_side());
        CHECK(retry1.cmd_seq == 1u);
        CHECK(retry1.accepted);
        CHECK(retry1.payload == bytes_of("P1"));
        srv2->stop();
        CHECK(store->close().is_ok());
    }

    // Case B (row 3.9): no count drops an ack the window has not had. A wire-2 window (epoch 77, so its
    // durable dedup record is written each time) with a recent list of 1: 5,000 commands later (past the
    // old 4,096 spillover bound), a retried seq 1 still gets its real outcome, never AckEvicted, and the
    // record in the store holds it.
    {
        store_ns::MemFs fs;
        std::unique_ptr<store_ns::Store> store;
        CHECK(store_ns::Store::open(fs, "spot4b", store_ns::OpenOptions{}, store).is_ok());

        sync_ns::MemoryChannelPair ch;
        sync_ns::ServerOptions sopts;
        sopts.max_cmd_history_per_client = 1;
        sync_ns::ServerSync srv(*store, ch.server_side(), sopts);
        srv.set_command_handler([&](const sync_ns::SyncCommand& c, store_ns::Transaction&, sync_ns::CommandResult& r) {
            r.cmd_seq = c.cmd_seq;
            r.accepted = true;
            r.code = 0;
            r.payload = (c.cmd_seq == 1) ? bytes_of("P1") : bytes_of("P2");
            return store_ns::Status::ok();
        });
        CHECK(srv.start().is_ok());

        auto wire2 = [&](std::uint64_t seq, const std::string& in) {
            store_ns::Writer w;
            w.str("win-spot4b");
            w.u64(seq);
            w.str("op");
            w.bytes(store_ns::ByteSpan(reinterpret_cast<const std::uint8_t*>(in.data()), in.size()));
            w.u64(77);  // the client epoch: wire 2
            return sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::Command, w.out());
        };
        auto c1 = wire2(1, "in1");
        auto c2 = wire2(2, "in2");
        ch.inject_window_to_server(sync_ns::kChannelCmd, c1);
        CHECK(srv.tick().is_ok());
        (void)read_ack(ch.window_side());

        (void)c2;
        for (std::uint64_t seq = 2; seq <= 5001; ++seq) {
            ch.inject_window_to_server(sync_ns::kChannelCmd, wire2(seq, "in"));
            CHECK(srv.tick().is_ok());
            (void)read_ack(ch.window_side());
        }

        ch.inject_window_to_server(sync_ns::kChannelCmd, c1);
        CHECK(srv.tick().is_ok());
        auto retry1 = read_ack(ch.window_side());
        CHECK(retry1.cmd_seq == 1u);
        CHECK(retry1.accepted);
        CHECK(retry1.code == 0u);
        CHECK(retry1.payload == bytes_of("P1"));
        CHECK(store->get(sync_ns::kSyncDedupKind, "win-spot4b#77").has_value());
        srv.stop();
        CHECK(store->close().is_ok());
    }

    // Case C (row 3.9 review, decision A): a wire-2 window that never reports what it received. Its
    // unreported acks are bounded by bytes (max_unreported_ack_bytes; 4 MiB by default, v1's
    // kMaxDiffBytes): past the bound the server drops the link, never stops reading sync.cmd (the
    // report comes there). Every command ran once, and its outcome stays in the durable record.
    {
        store_ns::MemFs fs;
        std::unique_ptr<store_ns::Store> store;
        CHECK(store_ns::Store::open(fs, "spot4c", store_ns::OpenOptions{}, store).is_ok());
        sync_ns::MemoryChannelPair ch;
        sync_ns::ServerOptions sopts;
        sopts.max_unreported_ack_bytes = 1000;  // each ack below keeps 32 + 100 bytes
        sync_ns::ServerSync srv(*store, ch.server_side(), sopts);
        int ran = 0;
        srv.set_command_handler([&](const sync_ns::SyncCommand& c, store_ns::Transaction&, sync_ns::CommandResult& r) {
            ++ran;
            r.cmd_seq = c.cmd_seq;
            r.accepted = true;
            r.payload = bytes_of(std::string(100, 'p'));
            return store_ns::Status::ok();
        });
        CHECK(srv.start().is_ok());
        auto wire2 = [&](std::uint64_t seq) {
            store_ns::Writer w;
            w.str("win-silent");
            w.u64(seq);
            w.str("op");
            const std::string in = "in";
            w.bytes(store_ns::ByteSpan(reinterpret_cast<const std::uint8_t*>(in.data()), in.size()));
            w.u64(88);
            return sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::Command, w.out());
        };
        for (std::uint64_t seq = 1; seq <= 7; ++seq) {  // 7 x 132 = 924 bytes: within the bound
            ch.inject_window_to_server(sync_ns::kChannelCmd, wire2(seq));
            CHECK(srv.tick().is_ok());
            CHECK(read_ack(ch.window_side()).accepted);
        }
        CHECK(srv.links_dropped() == 0);
        ch.inject_window_to_server(sync_ns::kChannelCmd, wire2(8));  // 1056 bytes: past it
        const auto st = srv.tick();
        CHECK(st.code == sync_ns::Code::Closed);
        CHECK(st.message.find("sync link dropped (unreported-acks)") == 0);
        CHECK(srv.links_dropped() == 1);
        CHECK(srv.cmd_read_stalls() == 0);  // the read was never stopped
        CHECK(ran == 8);                    // the eighth ran once; its outcome waits in the record
        CHECK(store->get(sync_ns::kSyncDedupKind, "win-silent#88").has_value());
        CHECK(srv.held_ack_bytes("win-silent") == 8u * 132u);

        // The next link, with a watermark that has not moved (a stalled window reports 0 again): its
        // resends of 1-8 are answered from the list, nothing runs again and nothing drops.
        auto hello = [&](std::uint64_t watermark) {
            store_ns::Writer w;
            w.str("win-silent");
            w.u64(0);
            w.u64(watermark);
            w.u8(0);
            w.u64(88);
            ch.inject_window_to_server(sync_ns::kChannelState,
                                       sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::WindowHello, w.out()));
        };
        hello(0);
        CHECK(srv.tick().is_ok());
        for (std::uint64_t seq = 1; seq <= 8; ++seq) {
            ch.inject_window_to_server(sync_ns::kChannelCmd, wire2(seq));
            CHECK(srv.tick().is_ok());
            const auto a = read_ack(ch.window_side());
            CHECK(a.cmd_seq == seq && a.accepted && a.payload == bytes_of(std::string(100, 'p')));
        }
        CHECK(ran == 8);
        CHECK(srv.links_dropped() == 1);
        // A new command while still past the bound is not run: the link drops again and the acks held
        // do not grow (without the check before the run, each new link would run one more).
        ch.inject_window_to_server(sync_ns::kChannelCmd, wire2(9));
        const auto st2 = srv.tick();
        CHECK(st2.code == sync_ns::Code::Closed);
        CHECK(st2.message.find("sync link dropped (unreported-acks)") == 0);
        CHECK(ran == 8);
        CHECK(srv.links_dropped() == 2);
        CHECK(srv.held_ack_bytes("win-silent") == 8u * 132u);
        // On the next link seq 9 overtakes the hello (sync.state and sync.cmd are not ordered): it is
        // held, not dropped, since the hello on its way may lower the count.
        ch.inject_window_to_server(sync_ns::kChannelCmd, wire2(9));
        CHECK(srv.tick().is_ok());
        CHECK(srv.held_cmds("win-silent") == 1u);
        CHECK(ran == 8);
        CHECK(srv.links_dropped() == 2);
        // A hello whose watermark has not moved: the held seq 9 is judged after it, and the link drops.
        hello(0);
        const auto st3 = srv.tick();
        CHECK(st3.code == sync_ns::Code::Closed);
        CHECK(st3.message.find("sync link dropped (unreported-acks)") == 0);
        CHECK(ran == 8);
        CHECK(srv.links_dropped() == 3);
        CHECK(srv.held_cmds("win-silent") == 0u);
        // Again seq 9 before the hello, and now the window reports (watermark 8): the list empties
        // and the held seq 9 runs once.
        ch.inject_window_to_server(sync_ns::kChannelCmd, wire2(9));
        CHECK(srv.tick().is_ok());
        CHECK(srv.held_cmds("win-silent") == 1u);
        hello(8);
        CHECK(srv.tick().is_ok());
        CHECK(srv.held_ack_bytes("win-silent") == 132u);  // only seq 9's ack, not yet reported
        const auto a9 = read_ack(ch.window_side());
        CHECK(a9.cmd_seq == 9u && a9.accepted);
        CHECK(ran == 9);
        CHECK(srv.links_dropped() == 3);
        srv.stop();
        CHECK(store->close().is_ok());
    }
}

// Closing an AI's primary session must not leave the primary pointing at the closed id: a wait that
// targets the primary (session 0) belongs to an open session, never a closed one.
void test_close_primary_never_wakes_a_closed_session() {
    // wake_session never answers a session that is not open, even when handed a stale primary.
    CHECK(sync_ns::wake_session(1, 0, {2}) != 1);
    CHECK(sync_ns::wake_session(1, 3, {2}) != 1);
    CHECK(sync_ns::wake_session(1, 2, {2}) == 2);
    CHECK(sync_ns::wake_session(1, 0, {1, 2}) == 1);

    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s-close-primary", store_ns::OpenOptions{}, store).is_ok());
    auto engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(false).is_ok());
    CHECK(engine->register_session("alpha", 1, true).is_ok());
    CHECK(engine->register_session("alpha", 2, false).is_ok());
    CHECK(engine->register_session("alpha", 3, false).is_ok());
    // An ownership aimed at the primary (session 0) keeps the primary waiting.
    CHECK(engine->declare_ownership({"own-p", "alpha", 0, "bench", false}).is_ok());
    CHECK(engine->activity_for(1) != sync_ns::Activity::Idle);
    CHECK(engine->activity_for(2) == sync_ns::Activity::Idle);

    // Close the primary: the wait moves to an open session (the lowest open one), not to the closed id.
    CHECK(engine->close_session(1).is_ok());
    CHECK(engine->activity_for(2) != sync_ns::Activity::Idle);
    CHECK(engine->activity_for(3) == sync_ns::Activity::Idle);

    // The re-picked primary is durable: a reopen of the store still has the wait on session 2.
    engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(true).is_ok());
    CHECK(engine->activity_for(2) != sync_ns::Activity::Idle);

    // Close every session of the AI: no primary is left, and a new session becomes the primary.
    CHECK(engine->close_session(2).is_ok());
    CHECK(engine->activity_for(3) != sync_ns::Activity::Idle);
    CHECK(engine->close_session(3).is_ok());
    CHECK(engine->register_session("alpha", 4, false).is_ok());
    CHECK(engine->activity_for(4) != sync_ns::Activity::Idle);
}

// A state update that arrives after its session closed (a late driver report) never reopens it: only
// register_session opens a session. (v1's archived-sessions-come-back bug, in the cursor ledger.)
void test_late_state_update_never_reopens_a_closed_session() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s-late-update", store_ns::OpenOptions{}, store).is_ok());
    auto engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(false).is_ok());
    CHECK(engine->register_session("alpha", 1, true).is_ok());
    CHECK(engine->register_session("alpha", 2, false).is_ok());
    // An ownership aimed at session 2 falls back to the primary (1) once 2 is closed.
    CHECK(engine->declare_ownership({"own-2", "alpha", 2, "bench", false}).is_ok());
    CHECK(engine->close_session(2).is_ok());
    CHECK(!engine->record_for(2).has_value());
    CHECK(engine->activity_for(1) != sync_ns::Activity::Idle);

    sync_ns::SessionActivityInputs late;
    late.session_id = 2;
    late.ai = "alpha";
    late.open_turn = true;
    CHECK(!engine->set_session_state(late).is_ok());
    CHECK(!engine->record_for(2).has_value());
    CHECK(engine->activity_for(2) == sync_ns::Activity::Idle);
    CHECK(engine->activity_for(1) != sync_ns::Activity::Idle);

    // Durable too: a reopen of the store has no session 2.
    engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(true).is_ok());
    CHECK(!engine->record_for(2).has_value());

    // An explicit open is the way back.
    CHECK(engine->register_session("alpha", 2, false).is_ok());
    CHECK(engine->set_session_state(late).is_ok());
    CHECK(engine->record_for(2).has_value());
    CHECK(engine->activity_for(2) != sync_ns::Activity::Idle);
}

// A close whose store transaction fails leaves memory and disk agreeing: the session is still open in
// both, and the close reports the failure; a reopen finds it open too. (A failed close that memory took as
// done came back on the next open(), and a close that comes back is v1's bug again.)
void test_failed_close_keeps_memory_and_disk_agreeing() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s-failed-close", store_ns::OpenOptions{}, store).is_ok());
    auto engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(false).is_ok());
    CHECK(engine->register_session("alpha", 1, true).is_ok());
    CHECK(engine->register_session("alpha", 2, false).is_ok());

    fs.fail_next_write(16);
    const bool closed = engine->close_session(1).is_ok();
    fs.clear_faults();
    CHECK(!closed);
    // Memory: the close did not happen, so session 1 is open and still the primary.
    CHECK(engine->is_open(1));
    CHECK(engine->record_for(1).has_value());
    CHECK(engine->primary_of("alpha") == 1);

    // Disk: a fresh engine on a reopened store agrees.
    engine.reset();
    store.reset();
    fs.clean_reboot();
    CHECK(store_ns::Store::open(fs, "s-failed-close", store_ns::OpenOptions{}, store).is_ok());
    engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(true).is_ok());
    CHECK(engine->is_open(1));
    CHECK(engine->primary_of("alpha") == 1);

    // A close that commits is closed in both.
    CHECK(engine->close_session(1).is_ok());
    CHECK(!engine->is_open(1));
    engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(true).is_ok());
    CHECK(!engine->is_open(1));
    CHECK(engine->primary_of("alpha") == 2);
}

// The same of everything else that changes a session: a write that fails changes neither, and one done again is done.
void test_failed_session_writes_keep_memory_and_disk_agreeing() {
    // Refused before a byte is written, as when the descriptors for it cannot be had: the store goes on.
    struct Refusing final : store_ns::MemFs {
        bool refuses = false;
        store_ns::Status ready_to_commit() override {
            return refuses ? store_ns::Status::refused("no descriptor left") : store_ns::Status::ok();
        }
    } fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s-failed-writes", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::SessionCursorEngine engine(*store);
    CHECK(engine.open(false).is_ok());
    CHECK(engine.register_session("alpha", 1, true).is_ok());
    const auto fails = [&](auto&& write) {
        fs.refuses = true;
        const bool ok = write().is_ok();
        fs.refuses = false;
        return !ok;
    };

    CHECK(fails([&] { return engine.register_session("alpha", 2, true); }));
    CHECK(!engine.is_open(2) && !engine.inputs_for(2) && engine.primary_of("alpha") == 1);

    sync_ns::SessionActivityInputs busy;
    busy.session_id = 1;
    busy.ai = "alpha";
    busy.open_turn = true;
    CHECK(fails([&] { return engine.set_session_state(busy); }));
    CHECK(!engine.inputs_for(1)->open_turn && engine.activity_for(1) == sync_ns::Activity::Idle);

    CHECK(engine.declare_ownership({"own-1", "alpha", 1, "a bench", false}).is_ok());
    CHECK(engine.activity_for(1) == sync_ns::Activity::Working);
    CHECK(fails([&] { return engine.blank_slate("alpha"); }));
    CHECK(!engine.stopped("alpha") && engine.activity_for(1) == sync_ns::Activity::Working);
    CHECK(engine.blank_slate("alpha").is_ok());
    CHECK(engine.stopped("alpha") && engine.activity_for(1) == sync_ns::Activity::Idle);

    // Done again it is written: with memory changed by the one that failed, the next found nothing left to write.
    CHECK(fails([&] { return engine.prompted_by_person("alpha"); }));
    CHECK(engine.stopped("alpha"));
    CHECK(engine.prompted_by_person("alpha").is_ok());
    sync_ns::SessionCursorEngine reopened(*store);
    CHECK(reopened.open(true).is_ok());
    CHECK(!reopened.stopped("alpha") && !reopened.is_open(2));
}

// open() repairs a stored primary that names a session with no record, and writes the repair: a second
// open without any close reads the repaired primary from the store.
void test_open_writes_the_repaired_primary() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "s-repair-primary", store_ns::OpenOptions{}, store).is_ok());
    auto engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(false).is_ok());
    CHECK(engine->register_session("alpha", 3, true).is_ok());
    CHECK(engine->register_session("alpha", 5, false).is_ok());
    engine.reset();

    auto stored_primary = [&]() -> std::uint64_t {
        auto rec = store->get(sync_ns::kKindSessionWaits, "meta/primary/alpha");
        if (!rec) return 0;
        store_ns::Reader rd(rec->value);
        const std::uint64_t v = rd.u64();
        return rd.ok() ? v : 0;
    };
    CHECK(store->transact([&](store_ns::Transaction& tx) {
        store_ns::Writer w;
        w.u64(99);  // a session with no record
        return tx.put(sync_ns::kKindSessionWaits, "meta/primary/alpha", w.take());
    }).is_ok());
    CHECK(stored_primary() == 99);

    // The repair's write fails: open() reports it and memory keeps the stored primary, so the two agree.
    engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    fs.fail_next_write(16);
    const bool opened = engine->open(false).is_ok();
    fs.clear_faults();
    CHECK(!opened);
    CHECK(engine->primary_of("alpha") == 99);
    engine.reset();
    store.reset();
    fs.clean_reboot();
    CHECK(store_ns::Store::open(fs, "s-repair-primary", store_ns::OpenOptions{}, store).is_ok());
    CHECK(stored_primary() == 99);

    engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(false).is_ok());
    CHECK(engine->primary_of("alpha") == 3);
    CHECK(stored_primary() == 3);
    engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(false).is_ok());
    CHECK(engine->primary_of("alpha") == 3);
}


void test_h1_server_restart_without_handover_accepts_commands() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "h1-srv", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair channels;
    int real_executions = 0;
    auto make_handler = [&]() {
        return [&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& res) {
            ++real_executions;
            res.cmd_seq = cmd.cmd_seq;
            auto pst = tx.put("cmds", cmd.name + ":" + std::to_string(cmd.cmd_seq), cmd.payload);
            if (!pst.is_ok()) return pst;
            res.accepted = true;
            res.code = 0u;
            res.payload = bytes_of("ok-" + std::to_string(cmd.cmd_seq));
            return store_ns::Status::ok();
        };
    };

    auto srv1 = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    srv1->set_command_handler(make_handler());
    CHECK(srv1->start().is_ok());

    sync_ns::WindowOptions win_opts;
    win_opts.client_id = "win-h1";
    auto win = std::make_unique<sync_ns::WindowSync>(channels.window_side(), win_opts);
    pump(*srv1, *win);

    // Send 3 commands and verify all 3 execute cleanly.
    for (int i = 1; i <= 3; ++i) {
        std::uint64_t seq = 0;
        CHECK(win->send_command("cmd", bytes_of("p" + std::to_string(i)), &seq).is_ok());
        CHECK(seq == static_cast<std::uint64_t>(i));
    }
    pump(*srv1, *win);
    CHECK(real_executions == 3);
    auto acks1 = win->take_command_results();
    CHECK(acks1.size() == 3);
    for (const auto& a : acks1) CHECK(a.accepted && a.code == 0);

    // Restart ServerSync cleanly WITHOUT handover (simulating crash + fresh server over same durable store).
    srv1->stop();
    srv1.reset();
    auto srv2 = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    srv2->set_command_handler(make_handler());
    CHECK(srv2->start().is_ok());

    // Surviving window reconnects and sends commands 4..6 -> MUST execute (never OutOfOrder!).
    win->on_link_reconnected();
    pump(*srv2, *win);
    for (int i = 4; i <= 6; ++i) {
        std::uint64_t seq = 0;
        CHECK(win->send_command("cmd", bytes_of("p" + std::to_string(i)), &seq).is_ok());
        CHECK(seq == static_cast<std::uint64_t>(i));
    }
    pump(*srv2, *win);
    CHECK(real_executions == 6);
    auto acks2 = win->take_command_results();
    CHECK(acks2.size() == 3);
    for (std::size_t idx = 0; idx < 3; ++idx) {
        CHECK(acks2[idx].accepted);
        CHECK(acks2[idx].code == 0);
        CHECK(acks2[idx].cmd_seq == 4u + idx);
    }
    srv2->stop();
}

void test_h2_window_restart_same_client_id_executes_new_commands() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "h2-win", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair channels;
    std::vector<std::string> executed_payloads;
    auto srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    srv->set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& res) {
        std::string body = str_of(cmd.payload);
        executed_payloads.push_back(body);
        res.cmd_seq = cmd.cmd_seq;
        auto pst = tx.put("cmds", std::to_string(executed_payloads.size()), cmd.payload);
        if (!pst.is_ok()) return pst;
        res.accepted = true;
        res.code = 0u;
        res.payload = bytes_of("ran:" + body);
        return store_ns::Status::ok();
    });
    CHECK(srv->start().is_ok());

    // Incarnation 1 of client "win-1" sends seq 1.
    sync_ns::WindowOptions win_opts;
    win_opts.client_id = "win-1";
    {
        auto win1 = std::make_unique<sync_ns::WindowSync>(channels.window_side(), win_opts);
        pump(*srv, *win1);
        std::uint64_t seq = 0;
        CHECK(win1->send_command("action", bytes_of("old-before-restart"), &seq).is_ok());
        CHECK(seq == 1);
        pump(*srv, *win1);
        auto acks = win1->take_command_results();
        CHECK(acks.size() == 1 && acks[0].accepted && str_of(acks[0].payload) == "ran:old-before-restart");
        CHECK(executed_payloads.size() == 1);
    }

    // Incarnation 2 of the SAME client_id "win-1" starts fresh at seq 1 and sends a NEW command!
    {
        auto win2 = std::make_unique<sync_ns::WindowSync>(channels.window_side(), win_opts);
        pump(*srv, *win2);
        std::uint64_t seq = 0;
        CHECK(win2->send_command("action", bytes_of("new-after-restart"), &seq).is_ok());
        CHECK(seq == 1);
        pump(*srv, *win2);
        auto acks = win2->take_command_results();
        CHECK(acks.size() == 1 && acks[0].accepted);
        // MUST execute the new command and return its fresh ack, NOT the stale "ran:old-before-restart" ack!
        CHECK(executed_payloads.size() == 2);
        CHECK(str_of(acks[0].payload) == "ran:new-after-restart");
    }
    srv->stop();
}


void test_h1_dropped_ack_across_server_restart_executes_exactly_once() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "h1-drop-ack", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair channels;
    int real_executions = 0;
    auto make_tx_handler = [&]() {
        return [&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& res) {
            ++real_executions;
            res.cmd_seq = cmd.cmd_seq;
            auto pst = tx.put("cmds", cmd.name + ":" + std::to_string(cmd.cmd_seq), cmd.payload);
            if (!pst.is_ok()) return pst;
            res.accepted = true;
            res.code = 0u;
            res.payload = bytes_of("effect-once-" + std::to_string(cmd.cmd_seq));
            return store_ns::Status::ok();
        };
    };

    auto srv1 = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    srv1->set_command_handler(make_tx_handler());
    CHECK(srv1->start().is_ok());

    sync_ns::WindowOptions win_opts;
    win_opts.client_id = "win-drop-ack";
    auto win = std::make_unique<sync_ns::WindowSync>(channels.window_side(), win_opts);
    pump(*srv1, *win);

    // Send cmd 1; let srv1 execute it and emit CommandAck, then DROP the ack before win reads it!
    std::uint64_t seq1 = 0;
    CHECK(win->send_command("charge", bytes_of("tx-1"), &seq1).is_ok());
    CHECK(seq1 == 1);
    CHECK(srv1->tick().is_ok());
    CHECK(real_executions == 1);

    // Drop the CommandAck sitting on the window side of kChannelCmd.
    std::uint8_t discard[4096];
    std::size_t dropped = 0;
    CHECK(channels.window_side().receive(sync_ns::kChannelCmd, discard, sizeof(discard), dropped).is_ok());
    CHECK(dropped > 0);
    CHECK(win->pending_command_count() == 1);

    // Restart ServerSync cleanly on the SAME durable store WITHOUT handover!
    srv1->stop();
    srv1.reset();
    auto srv2 = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    srv2->set_command_handler(make_tx_handler());
    CHECK(srv2->start().is_ok());

    // Window reconnects and resends unacked cmd 1 -> MUST dedup from durable store (real_executions == 1)!
    win->on_link_reconnected();
    pump(*srv2, *win);
    CHECK(real_executions == 1);
    auto acks = win->take_command_results();
    CHECK(acks.size() == 1 && acks[0].accepted && acks[0].cmd_seq == 1);
    CHECK(str_of(acks[0].payload) == "effect-once-1");
    srv2->stop();
}


void test_h2_connection_binding_blocks_hijack_and_foreign_hello() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "h2-conn-bind", store_ns::OpenOptions{}, store).is_ok());

    sync_ns::MemoryChannelPair channels;
    auto srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    int execs = 0;
    srv->set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
        ++execs;
        r.cmd_seq = cmd.cmd_seq;
        auto pst = tx.put("cmds", "c:" + std::to_string(cmd.cmd_seq), cmd.payload);
        if (!pst.is_ok()) return pst;
        r.accepted = true;
        r.code = 0u;
        return store_ns::Status::ok();
    });
    CHECK(srv->start().is_ok());

    // Bind connection 1 to "win-A".
    CHECK(srv->bind_connection(1, "win-A").is_ok());
    srv->set_active_connection(1);

    // (a) Rogue Command on connection 1 claiming "win-B" MUST be refused!
    {
        store_ns::Writer w;
        w.str("win-B");
        w.u64(1);
        w.str("hijack");
        w.bytes(bytes_of("bad"));
        w.u64(999ULL);
        store_ns::Bytes frame = sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::Command, w.out());
        channels.inject_window_to_server(sync_ns::kChannelCmd, frame);
        CHECK(srv->tick().code == sync_ns::Code::Refused);
        CHECK(execs == 0);
    }

    // (b) Foreign WindowHello on connection 2 claiming "win-A" (already bound to live connection 1) MUST be refused!
    {
        CHECK(srv->bind_connection(2, "win-A").code == sync_ns::Code::Refused);
        srv->set_active_connection(2);
        store_ns::Writer w;
        w.str("win-A");
        w.u64(0);
        w.u64(99);
        w.u8(0);
        w.u64(777ULL);
        store_ns::Bytes frame = sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::WindowHello, w.out());
        channels.inject_window_to_server(sync_ns::kChannelState, frame);
        CHECK(srv->tick().code == sync_ns::Code::Refused);
    }

    // After connection 1 disconnects (unbind), connection 2 can legitimately bind "win-A".
    srv->unbind_connection(1);
    CHECK(srv->bind_connection(2, "win-A").is_ok());
    srv->stop();
}


void test_round3_corrupt_dedup_fails_closed() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "r3-corrupt-dedup", store_ns::OpenOptions{}, store).is_ok());

    // Seed a corrupt durable dedup record for ("win-corrupt", epoch=7).
    CHECK(store->transact([&](store_ns::Transaction& tx) {
        return tx.put(sync_ns::kSyncDedupKind, "win-corrupt#7", bytes_of("not-a-valid-dedup-record"));
    }).is_ok());

    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync srv(*store, channels.server_side());
    int execs = 0;
    srv.set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
        ++execs;
        r.cmd_seq = cmd.cmd_seq;
        auto pst = tx.put("cmds", "k-" + std::to_string(cmd.cmd_seq), cmd.payload);
        if (!pst.is_ok()) return pst;
        r.accepted = true;
        r.code = 0u;
        return store_ns::Status::ok();
    });
    CHECK(srv.start().is_ok());

    sync_ns::WindowOptions wopt;
    wopt.client_id = "win-corrupt";
    wopt.client_epoch = 7ULL;
    sync_ns::WindowSync win(channels.window_side(), wopt);
    pump(srv, win);

    std::uint64_t seq = 0;
    CHECK(win.send_command("op", bytes_of("payload"), &seq).is_ok());
    CHECK(seq == 1);
    CHECK(srv.tick().is_ok());
    // Window receives SyncError(Refused) on state channel AND refused CommandAck on cmd channel.
    const auto wt = win.tick();
    CHECK(wt.code == sync_ns::Code::Refused);
    (void)win.tick();

    auto acks = win.take_command_results();
    CHECK(acks.size() == 1);
    CHECK(!acks[0].accepted);
    CHECK(acks[0].code == static_cast<std::uint32_t>(sync_ns::Code::Refused));
    CHECK(execs == 0);
    CHECK(srv.executed_cmds() == 0);
    srv.stop();
}

void test_round3_dedup_never_leaks_to_snapshot_or_empty_delta() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "r3-dedup-no-leak", store_ns::OpenOptions{}, store).is_ok());

    CHECK(store->transact([&](store_ns::Transaction& tx) {
        return tx.put("cards", "c1", bytes_of("v1"));
    }).is_ok());

    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync srv(*store, channels.server_side());
    // Dedup-only command handler (writes NO user records; only ServerSync writes kSyncDedupKind).
    srv.set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction&, sync_ns::CommandResult& r) {
        r.cmd_seq = cmd.cmd_seq;
        r.accepted = true;
        r.code = 0;
        r.payload = bytes_of("noop-ok");
        return store_ns::Status::ok();
    });
    CHECK(srv.start().is_ok());

    sync_ns::WindowOptions wopt;
    wopt.client_id = "win-noleak";
    wopt.client_epoch = 11ULL;
    sync_ns::WindowSync win(channels.window_side(), wopt);
    pump(srv, win);
    CHECK(win.kinds().count(sync_ns::kSyncDedupKind) == 0);
    CHECK(win.list(sync_ns::kSyncDedupKind).empty());

    const std::uint64_t deltas_before = srv.deltas_sent();
    std::uint64_t seq = 0;
    CHECK(win.send_command("noop", bytes_of("x"), &seq).is_ok());
    pump(srv, win);
    // Dedup-only transaction must NOT emit a count-0 DeltaBatch!
    CHECK(srv.deltas_sent() == deltas_before);

    // Subsequent user write after a skipped dedup-only tx must still sync cleanly with zero OutOfOrder!
    CHECK(store->transact([&](store_ns::Transaction& tx) {
        return tx.put("cards", "c2", bytes_of("v2"));
    }).is_ok());
    pump(srv, win);
    CHECK(win.out_of_order_refusals() == 0);
    CHECK(win.get("cards", "c2").has_value());
    CHECK(win.list(sync_ns::kSyncDedupKind).empty());

    // Force a fresh snapshot after dedup puts have occurred: kSyncDedupKind must NOT appear!
    srv.unbind_connection(1);
    sync_ns::WindowOptions wopt2;
    wopt2.client_id = "win-noleak-snap";
    wopt2.client_epoch = 12ULL;
    sync_ns::WindowSync win2(channels.window_side(), wopt2);
    pump(srv, win2);
    CHECK(win2.kinds().count(sync_ns::kSyncDedupKind) == 0);
    CHECK(win2.list(sync_ns::kSyncDedupKind).empty());
    CHECK(win2.get("cards", "c1").has_value());
    CHECK(win2.get("cards", "c2").has_value());
    srv.stop();
}


// Finding 1 (PR #1303 review): the reconnect hello from WindowSync::tick() must carry the acked
// watermark and the epoch, so a command lost in an outage before the server read it still runs once
// on a server restarted without handover. The old tick hello counted the pending command as acked,
// and the server answered it AckEvicted without running it.
void test_h1_command_lost_in_outage_runs_once_after_restart() {
    for (int earlier = 0; earlier <= 1; ++earlier) {
        store_ns::MemFs fs;
        std::unique_ptr<store_ns::Store> store;
        CHECK(store_ns::Store::open(fs, "h1-lost-cmd", store_ns::OpenOptions{}, store).is_ok());
        sync_ns::MemoryChannelPair channels;
        int executions = 0;
        auto make_handler = [&]() {
            return [&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& res) {
                ++executions;
                auto pst = tx.put("cmds", "c" + std::to_string(cmd.cmd_seq), cmd.payload);
                if (!pst.is_ok()) return pst;
                res.accepted = true;
                res.code = 0u;
                return store_ns::Status::ok();
            };
        };
        auto srv1 = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
        srv1->set_command_handler(make_handler());
        CHECK(srv1->start().is_ok());
        sync_ns::WindowOptions wopt;
        wopt.client_id = "win-lost";
        sync_ns::WindowSync win(channels.window_side(), wopt);
        pump(*srv1, win);

        std::uint64_t expect_seq = 1;
        if (earlier == 1) {
            // An earlier command leaves a durable record; the lost one is seq 2.
            CHECK(win.send_command("op", bytes_of("first"), nullptr).is_ok());
            pump(*srv1, win);
            CHECK(executions == 1);
            CHECK(win.take_command_results().size() == 1);
            expect_seq = 2;
        }

        channels.set_outage(true);
        std::uint64_t seq = 0;
        CHECK(win.send_command("op", bytes_of("lost"), &seq).is_ok());
        CHECK(seq == expect_seq);
        channels.set_outage(false);

        srv1->stop();
        srv1.reset();
        auto srv2 = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
        srv2->set_command_handler(make_handler());
        CHECK(srv2->start().is_ok());
        win.on_link_reconnected();
        pump(*srv2, win);

        CHECK(executions == static_cast<int>(expect_seq));
        CHECK(store->get("cmds", "c" + std::to_string(expect_seq)).has_value());
        auto acks = win.take_command_results();
        CHECK(acks.size() == 1);
        CHECK(acks[0].cmd_seq == expect_seq && acks[0].accepted && acks[0].code == 0u);
        CHECK(win.pending_command_count() == 0);
        srv2->stop();
    }
}

// The same loss when the restarted server first made the session without an epoch (a
// ResyncRequest arrived before the hello). Entering the epoch must start from the durable record
// and the hello's watermark, never from the epoch-less session's figure.
void test_h1_epochless_session_then_hello_runs_pending_command() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "h1-epochless", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair channels;
    int executions = 0;
    auto handler = [&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& res) {
        ++executions;
        auto pst = tx.put("cmds", "c" + std::to_string(cmd.cmd_seq), cmd.payload);
        if (!pst.is_ok()) return pst;
        res.accepted = true;
        return store_ns::Status::ok();
    };
    auto srv1 = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    srv1->set_command_handler(handler);
    CHECK(srv1->start().is_ok());
    sync_ns::WindowOptions wopt;
    wopt.client_id = "win-epochless";
    sync_ns::WindowSync win(channels.window_side(), wopt);
    pump(*srv1, win);
    for (int i = 0; i < 2; ++i) CHECK(win.send_command("op", bytes_of("x"), nullptr).is_ok());
    pump(*srv1, win);
    CHECK(executions == 2);
    CHECK(win.take_command_results().size() == 2);

    channels.set_outage(true);
    CHECK(win.send_command("op", bytes_of("lost"), nullptr).is_ok());
    channels.set_outage(false);
    srv1->stop();
    srv1.reset();
    auto srv2 = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    srv2->set_command_handler(handler);
    CHECK(srv2->start().is_ok());
    {
        store_ns::Writer w;
        w.str("win-epochless");
        w.u64(win.applied_seq());
        channels.inject_window_to_server(
            sync_ns::kChannelState,
            sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::ResyncRequest, w.out()));
        CHECK(srv2->tick().is_ok());
    }
    win.on_link_reconnected();
    pump(*srv2, win);
    CHECK(executions == 3);
    auto acks = win.take_command_results();
    CHECK(acks.size() == 1 && acks[0].cmd_seq == 3 && acks[0].accepted);
    CHECK(srv2->client_last_cmd_seq("win-epochless") == 3);
    srv2->stop();
}

// Finding 2 and 3 (PR #1303 review): a command whose transaction fails is rolled back, and its seq
// is consumed with a definite, durable Failed ack, so a real WindowSync goes on with seq + 1 and is
// never wedged OutOfOrder. A resend of the failed seq (ack lost, server restarted) gets the same
// Failed answer from the durable record and never runs the handler again.
void test_handler_failure_rolls_back_and_consumes_seq_with_definite_failed() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "r3-handler-abort", store_ns::OpenOptions{}, store).is_ok());
    // The cap is on a whole transaction's journal payload: room for the command and its dedup
    // record, not for the 8 KiB put the handler makes while `fail` is set.
    store->set_max_payload_for_test(4096);

    sync_ns::MemoryChannelPair channels;
    bool fail = true;
    int calls = 0;
    auto make_handler = [&]() {
        return [&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
            ++calls;
            // First write succeeds inside the transaction...
            auto s1 = tx.put("cmds", "partial-" + std::to_string(cmd.cmd_seq), bytes_of("should-rollback"));
            if (!s1.is_ok()) return s1;
            // Both puts stage successfully. While `fail` is set, the whole batch is refused before append.
            store_ns::Bytes second = fail ? store_ns::Bytes(8192, static_cast<std::uint8_t>('x')) : bytes_of("ok");
            auto s2 = tx.put("cmds", "second-" + std::to_string(cmd.cmd_seq), second);
            if (!s2.is_ok()) return s2;
            r.accepted = cmd.name != "explicit-refusal";
            r.code = 0;
            r.payload = bytes_of(r.accepted ? "committed" : "handler refused");
            return store_ns::Status::ok();
        };
    };
    auto srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    srv->set_command_handler(make_handler());
    CHECK(srv->start().is_ok());

    sync_ns::WindowOptions wopt;
    wopt.client_id = "win-abort";
    wopt.client_epoch = 21ULL;
    sync_ns::WindowSync win(channels.window_side(), wopt);
    pump(*srv, win);

    std::uint64_t seq = 0;
    CHECK(win.send_command("op", bytes_of("try1"), &seq).is_ok());
    CHECK(seq == 1);
    pump(*srv, win);
    CHECK(calls == 1);
    CHECK(!store->get("cmds", "partial-1").has_value());
    CHECK(!store->get("cmds", "second-1").has_value());
    CHECK(srv->client_last_cmd_seq("win-abort") == 1);
    CHECK(srv->executed_cmds() == 0);
    {
        auto acks = win.take_command_results();
        CHECK(acks.size() == 1);
        CHECK(acks[0].cmd_seq == 1 && !acks[0].accepted);
        CHECK(acks[0].code == static_cast<std::uint32_t>(sync_ns::Code::Failed));
        CHECK(str_of(acks[0].payload).find("journal transaction payload (") == 0);
        CHECK(win.pending_command_count() == 0);
    }

    // The same window goes on: seqs 2..4 all run and are accepted, none OutOfOrder.
    fail = false;
    for (std::uint64_t want = 2; want <= 4; ++want) {
        CHECK(win.send_command("op", bytes_of("next"), &seq).is_ok());
        CHECK(seq == want);
        pump(*srv, win);
        auto acks = win.take_command_results();
        CHECK(acks.size() == 1);
        CHECK(acks[0].cmd_seq == want && acks[0].accepted && acks[0].code == 0u);
        CHECK(store->get("cmds", "partial-" + std::to_string(want)).has_value());
    }
    CHECK(srv->executed_cmds() == 3);
    CHECK(win.pending_command_count() == 0);

    // seq 5 fails, its Failed ack is lost, the server restarts without handover, and the window
    // resends seq 5 on reconnect. The handler would now succeed, so a second run would show.
    fail = true;
    CHECK(win.send_command("op", bytes_of("try5"), &seq).is_ok());
    CHECK(seq == 5);
    CHECK(srv->tick().is_ok());
    CHECK(calls == 5);
    {
        std::uint8_t discard[4096];
        std::size_t dropped = 0;
        CHECK(channels.window_side().receive(sync_ns::kChannelCmd, discard, sizeof(discard), dropped).is_ok());
        CHECK(dropped > 0);
    }
    CHECK(win.pending_command_count() == 1);
    fail = false;
    srv->stop();
    srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    srv->set_command_handler(make_handler());
    CHECK(srv->start().is_ok());
    win.on_link_reconnected();
    pump(*srv, win);
    CHECK(calls == 5);
    CHECK(!store->get("cmds", "partial-5").has_value());
    {
        auto acks = win.take_command_results();
        CHECK(acks.size() == 1);
        CHECK(acks[0].cmd_seq == 5 && !acks[0].accepted);
        CHECK(acks[0].code == static_cast<std::uint32_t>(sync_ns::Code::Failed));
        CHECK(str_of(acks[0].payload).find("journal transaction payload (") == 0);
    }
    CHECK(win.send_command("op", bytes_of("six"), &seq).is_ok());
    CHECK(seq == 6);
    pump(*srv, win);
    {
        auto acks = win.take_command_results();
        CHECK(acks.size() == 1 && acks[0].cmd_seq == 6 && acks[0].accepted);
    }

    fail = true;
    CHECK(win.send_command("explicit-refusal", {}, &seq).is_ok() && seq == 7);
    pump(*srv, win);
    const auto acks = win.take_command_results();
    CHECK(acks.size() == 1 && acks[0].cmd_seq == 7 && !acks[0].accepted);
    CHECK(str_of(acks[0].payload) == "handler refused");
    CHECK(!store->get("cmds", "partial-7"));
    srv->stop();
}

void test_failed_refusal_dedup_sends_no_ack() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "failed-refusal", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync server(*store, channels.server_side());
    server.set_command_handler([&](const auto&, store_ns::Transaction& tx, auto&) {
        CHECK(tx.put("cmds", "would-be-written", bytes_of("effect")).is_ok());
        // The handler refuses before committing. Only the fallback write can hit the fault.
        fs.fail_next_write();
        return store_ns::Status::refused("fixture refused the command");
    });
    CHECK(server.start().is_ok());
    sync_ns::WindowOptions options;
    options.client_id = "failed-refusal-window";
    options.client_epoch = 21;
    sync_ns::WindowSync window(channels.window_side(), options);
    pump(server, window);

    const auto seq_before = store->seq();
    CHECK(window.send_command("op", bytes_of("try"), nullptr).is_ok());
    const auto result = server.tick();
    CHECK(store->failed() && !store->outcome_uncertain());
    CHECK(store->seq() == seq_before && !store->get("cmds", "would-be-written"));
    CHECK(server.client_last_cmd_seq(options.client_id) == 0);
    std::uint8_t frame[4096];
    std::size_t got = 0;
    CHECK(channels.window_side().receive(sync_ns::kChannelCmd, frame, sizeof(frame), got).is_ok());
    CHECK(got == 0 && window.pending_command_count() == 1);
    CHECK(result.code == sync_ns::Code::Failed);
}

void test_failed_hello_watermark_sends_no_state() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "failed-watermark", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync server(*store, channels.server_side());
    server.set_command_handler([](const auto&, store_ns::Transaction&, auto&) { return store_ns::Status::ok(); });
    CHECK(server.start().is_ok());
    sync_ns::WindowOptions options;
    options.client_id = "failed-watermark-window";
    options.client_epoch = 22;
    sync_ns::WindowSync window(channels.window_side(), options);
    pump(server, window);
    CHECK(window.send_command("op", bytes_of("try"), nullptr).is_ok());
    CHECK(server.tick().is_ok() && window.tick().is_ok());
    const auto acks = window.take_command_results();
    CHECK(acks.size() == 1 && acks[0].accepted && acks[0].cmd_seq == 1);
    CHECK(server.held_ack_bytes(options.client_id) > 0);
    channels.drop_channel_queues(sync_ns::kChannelCmd);
    channels.drop_channel_queues(sync_ns::kChannelState);

    store_ns::Writer hello;
    hello.str(options.client_id);
    hello.u64(0);  // applied sequence
    hello.u64(1);  // acknowledgment watermark
    hello.u8(1);   // fetch a fresh snapshot
    hello.u64(options.client_epoch);
    const auto frame = sync_ns::wire::encode_frame(options.version, sync_ns::wire::MsgType::WindowHello, hello.out());
    const auto seq_before = store->seq();
    fs.fail_next_write();
    channels.inject_window_to_server(sync_ns::kChannelState, frame);
    const auto result = server.tick();
    CHECK(store->failed() && !store->outcome_uncertain() && store->seq() == seq_before);
    std::uint8_t response[4096];
    std::size_t got = 0;
    CHECK(channels.window_side().receive(sync_ns::kChannelState, response, sizeof(response), got).is_ok());
    CHECK(got == 0);
    CHECK(result.code == sync_ns::Code::Failed);
}

// Finding 4 (PR #1303 review): durable dedup records are bounded. A new epoch of a client_id
// supersedes its older epochs, so window launches with one client_id keep one record.
void test_dedup_records_superseded_by_new_epoch() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "dedup-supersede", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair channels;
    auto handler = [&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
        auto pst = tx.put("cmds", std::to_string(cmd.cmd_seq), cmd.payload);
        if (!pst.is_ok()) return pst;
        r.accepted = true;
        return store_ns::Status::ok();
    };
    auto srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side());
    srv->set_command_handler(handler);
    CHECK(srv->start().is_ok());
    sync_ns::WindowOptions wopt;
    wopt.client_id = "win-relaunch";
    std::uint64_t last_epoch = 0;
    for (int launch = 0; launch < 5; ++launch) {
        sync_ns::WindowSync win(channels.window_side(), wopt);
        pump(*srv, win);
        CHECK(win.send_command("op", bytes_of("x"), nullptr).is_ok());
        pump(*srv, win);
        auto acks = win.take_command_results();
        CHECK(acks.size() == 1 && acks[0].accepted);
        last_epoch = win.client_epoch();
    }
    auto recs = store->list(sync_ns::kSyncDedupKind);
    CHECK(recs.size() == 1);
    CHECK(recs[0].key == "win-relaunch#" + std::to_string(last_epoch));
    srv->stop();
}

// Row 3.9: no count bound on dedup records (the cap was 256). 300 windows each have every outcome
// delivered: all 300 records stay, drained, holding no ack, and a restarted server loads them all.
void test_dedup_records_have_no_count() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "dedup-cap", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair channels;
    auto handler = [&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
        auto pst = tx.put("cmds", cmd.client_id + std::to_string(cmd.cmd_seq), cmd.payload);
        if (!pst.is_ok()) return pst;
        r.accepted = true;
        return store_ns::Status::ok();
    };
    sync_ns::ServerOptions sopt;
    auto srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side(), sopt);
    srv->set_command_handler(handler);
    CHECK(srv->start().is_ok());
    auto run_window = [&](const std::string& id, std::uint64_t epoch) {
        srv->unbind_connection(1);
        sync_ns::WindowOptions wopt;
        wopt.client_id = id;
        wopt.client_epoch = epoch;
        sync_ns::WindowSync win(channels.window_side(), wopt);
        pump(*srv, win);
        CHECK(win.send_command("op", bytes_of("x"), nullptr).is_ok());
        pump(*srv, win);
        auto acks = win.take_command_results();
        CHECK(acks.size() == 1 && acks[0].accepted);
        pump(*srv, win);  // its watermark reaches the server: the record is drained
        CHECK(store->get(sync_ns::kSyncDedupKind, id + "#" + std::to_string(epoch)).has_value());
    };
    for (int i = 0; i < 300; ++i) run_window("w" + std::to_string(i), 100 + static_cast<std::uint64_t>(i));
    run_window("w3", 403);  // a new epoch of w3 supersedes w3#103
    CHECK(store->list(sync_ns::kSyncDedupKind).size() == 300);
    CHECK(!store->get(sync_ns::kSyncDedupKind, "w3#103").has_value());
    CHECK(srv->durable_dedup_records() == 300);
    CHECK(srv->drained_dedup_acks() == 0);
    srv->stop();
    srv = std::make_unique<sync_ns::ServerSync>(*store, channels.server_side(), sopt);
    CHECK(srv->start().is_ok());
    CHECK(srv->durable_dedup_records() == 300);
    srv->stop();
}

// Round 5 review, finding 1: a command that reaches the server before the reconnect hello must
// not enter the epoch in a way that hides the hello's watermark. Reviewer's repro, no restart:
// window B (same client_id, new epoch) supersedes A's record, then A reconnects and sends.
void review_r1_cmd_before_hello_wedges() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "r1-before-hello", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair channels;
    int executions = 0;
    sync_ns::ServerSync srv(*store, channels.server_side());
    srv.set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
        ++executions;
        auto pst = tx.put("cmds", std::to_string(executions) + ":" + std::to_string(cmd.cmd_seq), cmd.payload);
        if (!pst.is_ok()) return pst;
        r.accepted = true;
        return store_ns::Status::ok();
    });
    CHECK(srv.start().is_ok());
    sync_ns::WindowOptions aopt;
    aopt.client_id = "window-1";
    aopt.client_epoch = 1001;
    sync_ns::WindowSync a(channels.window_side(), aopt);
    pump(srv, a);
    CHECK(a.send_command("op", bytes_of("a1"), nullptr).is_ok());
    CHECK(a.send_command("op", bytes_of("a2"), nullptr).is_ok());
    pump(srv, a);
    CHECK(a.take_command_results().size() == 2);
    {
        sync_ns::WindowOptions bopt;
        bopt.client_id = "window-1";
        bopt.client_epoch = 2002;
        sync_ns::WindowSync b(channels.window_side(), bopt);
        pump(srv, b);
        CHECK(b.send_command("op", bytes_of("b1"), nullptr).is_ok());
        pump(srv, b);
        CHECK(b.take_command_results().size() == 1);
    }
    a.on_link_reconnected();
    std::uint64_t seq = 0;
    CHECK(a.send_command("op", bytes_of("a3"), &seq).is_ok());
    CHECK(seq == 3);
    CHECK(srv.tick().is_ok());
    pump(srv, a);
    CHECK(a.send_command("op", bytes_of("a4"), &seq).is_ok());
    pump(srv, a);
    auto acks = a.take_command_results();
    CHECK(acks.size() == 2);
    for (const auto& r : acks) CHECK(r.accepted && r.code == 0u);
    CHECK(acks[0].cmd_seq == 3 && acks[1].cmd_seq == 4);
    CHECK(a.pending_command_count() == 0);
    CHECK(executions == 5);
    srv.stop();
}

// Round 5 review, finding 2: superseding an epoch must never erase a record its window has not
// drained. Reviewer's repro: A's a2 runs but its ack is lost, B (same client_id) runs b1, A
// reconnects: a2 must not run again.
void review_r2_superseded_rerun() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "r2-supersede", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair channels;
    std::vector<std::string> ran;
    sync_ns::ServerSync srv(*store, channels.server_side());
    srv.set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
        ran.push_back(str_of(cmd.payload));
        auto pst = tx.put("cmds", std::to_string(ran.size()), cmd.payload);
        if (!pst.is_ok()) return pst;
        r.accepted = true;
        return store_ns::Status::ok();
    });
    CHECK(srv.start().is_ok());
    sync_ns::WindowOptions aopt;
    aopt.client_id = "window-1";
    aopt.client_epoch = 1001;
    sync_ns::WindowSync a(channels.window_side(), aopt);
    pump(srv, a);
    CHECK(a.send_command("op", bytes_of("a1"), nullptr).is_ok());
    pump(srv, a);
    CHECK(a.take_command_results().size() == 1);
    CHECK(a.send_command("op", bytes_of("a2"), nullptr).is_ok());
    CHECK(srv.tick().is_ok());
    CHECK(ran.size() == 2);
    channels.drop_channel_queues(sync_ns::kChannelCmd);  // a2's ack is lost
    {
        sync_ns::WindowOptions bopt;
        bopt.client_id = "window-1";
        bopt.client_epoch = 2002;
        sync_ns::WindowSync b(channels.window_side(), bopt);
        pump(srv, b);
        CHECK(b.send_command("op", bytes_of("b1"), nullptr).is_ok());
        pump(srv, b);
        CHECK(b.take_command_results().size() == 1);
    }
    a.on_link_reconnected();
    pump(srv, a);
    CHECK((ran == std::vector<std::string>{"a1", "a2", "b1"}));
    auto acks = a.take_command_results();
    CHECK(acks.size() == 1 && acks[0].cmd_seq == 2 && acks[0].accepted);
    CHECK(a.pending_command_count() == 0);
    srv.stop();
}

// Finding 1, server side: sync.cmd read before sync.state. A command ahead of a record that lags
// the window is held unanswered until the hello, then runs; never OutOfOrder.
void test_cmd_read_before_hello_is_held_then_runs() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "cmd-before-hello", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair channels;
    int executions = 0;
    sync_ns::ServerSync srv(*store, channels.server_side());
    srv.set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
        ++executions;
        auto pst = tx.put("cmds", std::to_string(executions) + ":" + std::to_string(cmd.cmd_seq), cmd.payload);
        if (!pst.is_ok()) return pst;
        r.accepted = true;
        return store_ns::Status::ok();
    });
    CHECK(srv.start().is_ok());
    sync_ns::WindowOptions aopt;
    aopt.client_id = "shared";
    aopt.client_epoch = 1001;
    sync_ns::WindowSync a(channels.window_side(), aopt);
    pump(srv, a);
    CHECK(a.send_command("op", bytes_of("a1"), nullptr).is_ok());
    CHECK(a.send_command("op", bytes_of("a2"), nullptr).is_ok());
    pump(srv, a);
    CHECK(a.take_command_results().size() == 2);
    {
        // A drained its record (watermark 2), so B's command erases it: A's durable record is gone.
        sync_ns::WindowOptions bopt;
        bopt.client_id = "shared";
        bopt.client_epoch = 2002;
        sync_ns::WindowSync b(channels.window_side(), bopt);
        pump(srv, b);
        CHECK(b.send_command("op", bytes_of("b1"), nullptr).is_ok());
        pump(srv, b);
    }
    CHECK(!store->get(sync_ns::kSyncDedupKind, "shared#1001").has_value());
    a.on_link_reconnected();
    std::uint64_t seq = 0;
    CHECK(a.send_command("op", bytes_of("a3"), &seq).is_ok());
    CHECK(seq == 3);
    channels.hold_window_to_server(sync_ns::kChannelState, true);
    CHECK(a.tick().is_ok());   // hello (held on sync.state) then a3 on sync.cmd
    CHECK(srv.tick().is_ok());  // reads a3 alone: no record, no hello yet
    CHECK(executions == 3);
    CHECK(a.tick().is_ok());
    CHECK(a.take_command_results().empty());  // held, not answered OutOfOrder
    channels.hold_window_to_server(sync_ns::kChannelState, false);
    pump(srv, a);
    CHECK(executions == 4);
    auto acks = a.take_command_results();
    CHECK(acks.size() == 1 && acks[0].cmd_seq == 3 && acks[0].accepted);
    CHECK(srv.client_last_cmd_seq("shared") == 3);
    srv.stop();
}

// A disconnected window can still replay a command with an unread outcome: an undrained record is
// never dropped, however many there are (row 3.9: 300, past the old cap of 256).
void test_dedup_cap_preserves_undrained_windows() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "dedup-undrained", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerOptions sopt;
    sync_ns::ServerSync srv(*store, channels.server_side(), sopt);
    srv.set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
        auto pst = tx.put("cmds", cmd.client_id, cmd.payload);
        if (!pst.is_ok()) return pst;
        r.accepted = true;
        return store_ns::Status::ok();
    });
    CHECK(srv.start().is_ok());
    for (int i = 0; i < 300; ++i) {
        srv.unbind_connection(1);
        sync_ns::WindowOptions wopt;
        wopt.client_id = "u" + std::to_string(i);
        sync_ns::WindowSync win(channels.window_side(), wopt);
        pump(srv, win);
        CHECK(win.send_command("op", bytes_of("x"), nullptr).is_ok());
        CHECK(srv.tick().is_ok());  // runs; the window never reads its ack, so never drains
        channels.drop_channel_queues(sync_ns::kChannelCmd);
    }
    auto recs = store->list(sync_ns::kSyncDedupKind);
    CHECK(recs.size() == 300);
    CHECK(srv.durable_dedup_records() == 300);
    srv.stop();
}

// Round 3 review, finding 1: a window from before epochs (sync wire 1, base layout) meets this
// server. Its hello's third field is next_cmd_seq, which counts commands sent, not acked, so the
// server must not take it as a watermark: seq 1, lost in a swap, runs once when resent. Raw
// base-layout frames, with and without a server handover; every frame back must read as a base
// window reads it (its version gate, the base ServerHello and CommandAck layouts).
void review_r3_old_window_lost_cmd_runs_once() {
    const sync_ns::SyncVersion v1{1, 0, 1};
    auto hello = [&](std::uint64_t next_cmd_seq) {
        store_ns::Writer w;
        w.str("window-1");
        w.u64(0);
        w.u64(next_cmd_seq);
        w.u8(0);
        return sync_ns::wire::encode_frame(v1, sync_ns::wire::MsgType::WindowHello, w.out());
    };
    auto cmd1 = [&]() {
        store_ns::Writer w;
        w.str("window-1");
        w.u64(1);
        w.str("op");
        w.bytes(bytes_of("c1"));
        return sync_ns::wire::encode_frame(v1, sync_ns::wire::MsgType::Command, w.out());
    };
    auto base_window_reads = [&](sync_ns::ChannelTransport& side, const char* chan,
                                 std::vector<sync_ns::CommandResult>* acks) {
        std::vector<std::uint8_t> buf;
        std::uint8_t tmp[65536];
        std::size_t got = 0;
        do {
            CHECK(side.receive(chan, tmp, sizeof(tmp), got).is_ok());
            buf.insert(buf.end(), tmp, tmp + got);
        } while (got > 0);
        for (;;) {
            sync_ns::wire::FrameHeader hdr;
            store_ns::Bytes body;
            bool ok_f = false;
            CHECK(sync_ns::wire::pop_frame(buf, hdr, body, ok_f).is_ok());
            if (!ok_f) break;
            CHECK(sync_ns::SyncVersion::compatible(v1, hdr.version));
            CHECK(static_cast<int>(hdr.type) <= static_cast<int>(sync_ns::wire::MsgType::SyncError));
            store_ns::Reader r(body);
            if (hdr.type == sync_ns::wire::MsgType::ServerHello) {
                (void)r.u8();
                (void)r.u64();
                (void)r.u64();
                CHECK(r.ok() && r.done());
            } else if (hdr.type == sync_ns::wire::MsgType::CommandAck && acks) {
                CHECK(r.str() == "window-1");
                sync_ns::CommandResult a;
                a.cmd_seq = r.u64();
                a.accepted = r.u8() != 0;
                a.code = r.u32();
                a.payload = r.bytes();
                CHECK(r.ok() && r.done());
                acks->push_back(a);
            }
        }
    };
    for (int path = 0; path < 2; ++path) {
        store_ns::MemFs fs;
        std::unique_ptr<store_ns::Store> store;
        CHECK(store_ns::Store::open(fs, "r3-old-window-" + std::to_string(path), store_ns::OpenOptions{}, store).is_ok());
        sync_ns::MemoryChannelPair ch;
        int executions = 0;
        auto handler = [&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
            ++executions;
            auto pst = tx.put("cmds", std::to_string(cmd.cmd_seq), cmd.payload);
            if (!pst.is_ok()) return pst;
            r.accepted = true;
            return store_ns::Status::ok();
        };
        auto srv1 = std::make_unique<sync_ns::ServerSync>(*store, ch.server_side());
        srv1->set_command_handler(handler);
        CHECK(srv1->start().is_ok());
        ch.inject_window_to_server(sync_ns::kChannelState, hello(0));
        CHECK(srv1->tick().is_ok());
        base_window_reads(ch.window_side(), sync_ns::kChannelState, nullptr);
        ch.inject_window_to_server(sync_ns::kChannelCmd, cmd1());  // seq 1 is sent...
        ch.drop_channel_queues(sync_ns::kChannelCmd);              // ...and lost in the swap
        store_ns::Bytes ho;
        CHECK(srv1->save_handover(ho).is_ok());
        srv1->stop();
        srv1.reset();
        auto srv2 = std::make_unique<sync_ns::ServerSync>(*store, ch.server_side());
        srv2->set_command_handler(handler);
        if (path == 1) CHECK(srv2->restore_handover(ho).is_ok());
        CHECK(srv2->start().is_ok());
        ch.inject_window_to_server(sync_ns::kChannelState, hello(1));  // seq 1 sent, never acked
        ch.inject_window_to_server(sync_ns::kChannelCmd, cmd1());
        CHECK(srv2->tick().is_ok());
        std::vector<sync_ns::CommandResult> acks;
        base_window_reads(ch.window_side(), sync_ns::kChannelState, nullptr);
        base_window_reads(ch.window_side(), sync_ns::kChannelCmd, &acks);
        CHECK(executions == 1);
        CHECK(acks.size() == 1 && acks[0].cmd_seq == 1 && acks[0].accepted);
        srv2->stop();
    }
}

// Round 3 review, finding 1, the other way: this window meets a server from before epochs. The
// test plays that server as base ServerSync::pump_channel did: base message types only (an
// unknown one clears its buffer and fails its tick), its version gate (SyncError on a mismatch),
// and the strict four-field hello (a longer one fails its tick and sends nothing). The window must
// refuse in one plain line naming the server as too old, never hang, send it no CommandWatermark,
// and keep its command pending.
void review_r3_new_window_meets_old_server() {
    const sync_ns::SyncVersion v1{1, 0, 1};
    sync_ns::MemoryChannelPair ch;
    sync_ns::WindowSync win(ch.window_side());
    CHECK(win.send_command("op", bytes_of("x"), nullptr).is_ok());
    int unknown_types = 0;
    int malformed_hellos = 0;
    auto send_v1 = [&](sync_ns::wire::MsgType type, const store_ns::Bytes& body) {
        store_ns::Bytes f = sync_ns::wire::encode_frame(v1, type, body);
        CHECK(ch.server_side().send(sync_ns::kChannelState, f.data(), f.size()).is_ok());
    };
    auto old_server_tick = [&]() {
        for (const char* chan : {sync_ns::kChannelState, sync_ns::kChannelCmd}) {
            std::vector<std::uint8_t> buf;
            std::uint8_t tmp[65536];
            std::size_t got = 0;
            do {
                CHECK(ch.server_side().receive(chan, tmp, sizeof(tmp), got).is_ok());
                buf.insert(buf.end(), tmp, tmp + got);
            } while (got > 0);
            for (;;) {
                sync_ns::wire::FrameHeader hdr;
                store_ns::Bytes body;
                bool ok_f = false;
                CHECK(sync_ns::wire::pop_frame(buf, hdr, body, ok_f).is_ok());
                if (!ok_f) break;
                if (static_cast<int>(hdr.type) > static_cast<int>(sync_ns::wire::MsgType::SyncError)) {
                    ++unknown_types;
                    return;
                }
                if (!sync_ns::SyncVersion::compatible(v1, hdr.version)) {
                    store_ns::Writer w;
                    w.u32(static_cast<std::uint32_t>(sync_ns::Code::VersionMismatch));
                    w.str("sync wire version mismatch");
                    send_v1(sync_ns::wire::MsgType::SyncError, w.out());
                    return;
                }
                if (hdr.type == sync_ns::wire::MsgType::WindowHello) {
                    store_ns::Reader r(body);
                    (void)r.str();
                    (void)r.u64();
                    (void)r.u64();
                    (void)r.u8();
                    if (!r.ok() || !r.done()) {
                        ++malformed_hellos;
                        return;
                    }
                    store_ns::Writer w;
                    w.u8(0);
                    w.u64(0);
                    w.u64(1);
                    send_v1(sync_ns::wire::MsgType::ServerHello, w.out());
                }
            }
        }
    };
    for (int i = 0; i < 4; ++i) {
        (void)win.tick();
        old_server_tick();
    }
    const sync_ns::Status st = win.tick();
    CHECK(st.code == sync_ns::Code::VersionMismatch);
    CHECK(win.last_error().code == sync_ns::Code::VersionMismatch);
    const std::string& why = win.last_error().message;
    CHECK(why.find("server") != std::string::npos && why.find("too old") != std::string::npos);
    CHECK(why.find('\n') == std::string::npos);
    CHECK(unknown_types == 0);
    CHECK(win.pending_command_count() == 1);
}

namespace r3 {
// The record-lag setup of test_cmd_read_before_hello_is_held_then_runs: A drained a1 and a2, B
// (same client_id) erased A's record, so A's next commands reach a server with no record for its
// epoch. A reconnects and queues a3 to a6; sync.state is held for one server tick, so the server
// reads a3 to a6 before the hello.
// The bytes one held command of HeldSetup ("shared", epoch 1001, op "op", payload "aN") takes, as
// the window encodes it (window_sync.cpp: client_id, seq, name, payload, epoch).
std::size_t held_body_bytes() {
    store_ns::Writer w;
    w.str("shared");
    w.u64(3);
    w.str("op");
    const std::string p = "a3";
    w.bytes(store_ns::ByteSpan(reinterpret_cast<const std::uint8_t*>(p.data()), p.size()));
    w.u64(1001);
    return w.out().size();
}

struct HeldSetup {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    sync_ns::MemoryChannelPair channels;
    std::vector<std::string> ran;
    std::unique_ptr<FlakyTransport> flaky;  // the server's side of the link
    std::unique_ptr<sync_ns::ServerSync> srv;
    std::unique_ptr<sync_ns::WindowSync> a;
    sync_ns::ServerOptions sopt;

    sync_ns::ServerSync::CommandHandler handler() {
        return [this](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
            ran.push_back(str_of(cmd.payload));
            auto pst = tx.put("cmds", std::to_string(ran.size()), cmd.payload);
            if (!pst.is_ok()) return pst;
            r.accepted = true;
            return store_ns::Status::ok();
        };
    }

    int held = 4;  // a3 .. a(2 + held) are sent before the hello

    void start(const std::string& name) {
        CHECK(store_ns::Store::open(fs, name, store_ns::OpenOptions{}, store).is_ok());
        flaky = std::make_unique<FlakyTransport>(channels.server_side());
        srv = std::make_unique<sync_ns::ServerSync>(*store, *flaky, sopt);
        srv->set_command_handler(handler());
        CHECK(srv->start().is_ok());
        sync_ns::WindowOptions aopt;
        aopt.client_id = "shared";
        aopt.client_epoch = 1001;
        a = std::make_unique<sync_ns::WindowSync>(channels.window_side(), aopt);
        pump(*srv, *a);
        CHECK(a->send_command("op", bytes_of("a1"), nullptr).is_ok());
        CHECK(a->send_command("op", bytes_of("a2"), nullptr).is_ok());
        pump(*srv, *a);
        CHECK(a->take_command_results().size() == 2);
        {
            sync_ns::WindowOptions bopt;
            bopt.client_id = "shared";
            bopt.client_epoch = 2002;
            sync_ns::WindowSync b(channels.window_side(), bopt);
            pump(*srv, b);
            CHECK(b.send_command("op", bytes_of("b1"), nullptr).is_ok());
            pump(*srv, b);
        }
        CHECK(!store->get(sync_ns::kSyncDedupKind, "shared#1001").has_value());
        a->on_link_reconnected();
        for (int i = 3; i < 3 + held; ++i) CHECK(a->send_command("op", bytes_of("a" + std::to_string(i)), nullptr).is_ok());
        channels.hold_window_to_server(sync_ns::kChannelState, true);
        CHECK(a->tick().is_ok());    // the hello (held on sync.state), then a3..a6 on sync.cmd
        CHECK(srv->tick().is_ok());  // reads sync.cmd before the hello
        CHECK(a->tick().is_ok());
        CHECK(a->take_command_results().empty());  // nothing answered before the hello
    }

    // Release the hello, then a7; every one of a3..a7 runs exactly once and is answered.
    void finish(sync_ns::ServerSync& s) {
        channels.hold_window_to_server(sync_ns::kChannelState, false);
        pump(s, *a);
        CHECK(a->send_command("op", bytes_of("a" + std::to_string(3 + held)), nullptr).is_ok());
        for (int i = 0; i < 64 && a->pending_command_count() != 0; ++i) pump(s, *a);  // bounded: 64 pumps
        auto acks = a->take_command_results();
        CHECK(acks.size() == static_cast<std::size_t>(held + 1));
        for (std::size_t i = 0; i < acks.size(); ++i) {
            CHECK(acks[i].cmd_seq == 3 + i);
            CHECK(acks[i].accepted && acks[i].code == 0u);
        }
        CHECK(a->pending_command_count() == 0);
        std::vector<std::string> want{"a1", "a2", "b1"};
        for (int i = 3; i <= 3 + held; ++i) want.push_back("a" + std::to_string(i));
        CHECK(ran == want);
    }
};
}  // namespace r3

// Round 3 review, finding 2: past the parked bound a held command was dropped unanswered, wedging
// the window. With the byte bound at two commands, a3 and a4 are held and a5 is past it; every one
// of a3..a7 must still run exactly once, in order.
void review_r3_held_bound_two_every_cmd_once() {
    r3::HeldSetup h;
    h.sopt.max_parked_bytes_per_client = 2 * r3::held_body_bytes();  // exactly two held, the third stalls
    h.start("r3-held-bound");
    CHECK(h.srv->held_cmds("shared") == 2);  // a3 and a4 held
    CHECK(h.srv->cmd_read_stalls() == 1);    // a5 stopped the read
    h.finish(*h.srv);
    h.srv->stop();
}

// The same, with an Engine swap while commands are held: the handover carries them.
void review_r3_held_cmds_survive_server_swap() {
    r3::HeldSetup h;
    h.sopt.max_parked_bytes_per_client = 2 * r3::held_body_bytes();  // exactly two held, the third stalls
    h.start("r3-held-swap");
    store_ns::Bytes ho;
    CHECK(h.srv->save_handover(ho).is_ok());
    h.srv->stop();
    h.srv.reset();
    sync_ns::ServerSync srv2(*h.store, h.channels.server_side(), h.sopt);
    srv2.set_command_handler(h.handler());
    CHECK(srv2.restore_handover(ho).is_ok());
    CHECK(srv2.start().is_ok());
    h.finish(srv2);
    srv2.stop();
}

// A replacement link receives the hello before the window replays pending
// commands. Neither parked commands nor bytes behind a stall may run early.
void test_reconnect_discards_old_link_held_commands() {
    r3::HeldSetup h;
    h.sopt.max_parked_bytes_per_client = 1;  // one held, the next stalls sync.cmd
    h.start("held-link-change");
    CHECK(h.srv->cmd_read_stalls() == 1);
    h.srv->unbind_connection(1);
    h.srv->set_active_connection(2);
    h.channels.drop_channel_queues(sync_ns::kChannelState);
    h.channels.drop_channel_queues(sync_ns::kChannelCmd);
    h.a->on_link_reconnected();
    h.channels.hold_window_to_server(sync_ns::kChannelState, false);
    CHECK(h.a->send_hello().is_ok());
    CHECK(h.srv->tick().is_ok());
    CHECK(h.ran.size() == 3);
    h.finish(*h.srv);
}

// Row 3.9: no count on held commands. 1,100 commands (past the old 1,024) sent before the hello are
// all held under the byte bound, sync.cmd never stalls, and every one runs exactly once in order.
void test_held_commands_have_no_count() {
    r3::HeldSetup h;
    h.held = 1100;
    h.sopt.max_parked_bytes_per_client = 1100 * r3::held_body_bytes() * 2;  // bytes for all, as the default is
    h.start("held-no-count");
    CHECK(h.srv->cmd_read_stalls() == 0);
    CHECK(h.srv->held_cmds("shared") == 1100);
    h.finish(*h.srv);
    h.srv->stop();
}

// Round 3 review, lesser 3: held commands are bounded by bytes too. With a byte bound below one
// command, one is held and sync.cmd stops at the next; every one of a3..a7 still runs once.
void review_r3_held_bound_by_bytes() {
    r3::HeldSetup h;
    h.sopt.max_parked_bytes_per_client = 1;
    h.start("r3-held-bytes");
    CHECK(h.srv->cmd_read_stalls() == 1);
    h.finish(*h.srv);
    h.srv->stop();
}

// One tick's share is a time: held commands and new ones cost what they cost, and the tick comes back.
// None overtakes another.
void test_a_ticks_share_is_time_too() {
    std::int64_t now = 0;
    r3::HeldSetup h;
    h.sopt.now_ms = [&] { return now; };
    h.start("time-share");              // a3..a6 are held
    const auto inner = h.handler();
    h.srv->set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
        now += 15;                      // the disk is slow
        return inner(cmd, tx, r);
    });
    CHECK(h.a->send_command("op", bytes_of("a7"), nullptr).is_ok());
    CHECK(h.a->send_command("op", bytes_of("a8"), nullptr).is_ok());
    h.channels.hold_window_to_server(sync_ns::kChannelState, false);
    std::size_t before = h.ran.size();
    int ticks = 0;
    do {
        const auto began = now;
        CHECK(h.srv->tick().is_ok());
        CHECK(now - began <= 4 * 15);   // two of the held ones reach 20 ms in each of its two turns
        CHECK(h.ran.size() > before);   // and each tick gets on
        before = h.ran.size();
        ++ticks;
    } while (h.srv->more_to_read() && ticks < 20);
    CHECK(ticks >= 2);
    CHECK((h.ran == std::vector<std::string>{"a1", "a2", "b1", "a3", "a4", "a5", "a6", "a7", "a8"}));
    CHECK(h.a->tick().is_ok());
    CHECK(h.a->pending_command_count() == 0);
    h.srv->stop();
}

// Many small frames in one buffer are read by their place in it, and one that is spoilt ends the reading.
void test_frames_are_read_by_their_place() {
    std::vector<std::uint8_t> buf;
    for (int i = 0; i < 1000; ++i) {
        store_ns::Writer w;
        w.u64(static_cast<std::uint64_t>(i));
        const auto f = sync_ns::wire::encode_frame({}, sync_ns::wire::MsgType::Command, w.out());
        buf.insert(buf.end(), f.begin(), f.end());
    }
    const auto whole = buf;
    std::size_t at = 0;
    for (int i = 0; i < 1000; ++i) {
        sync_ns::wire::FrameHeader hdr;
        store_ns::Bytes body;
        bool got = false;
        CHECK(sync_ns::wire::pop_frame_at(buf, at, hdr, body, got).is_ok() && got);
        store_ns::Reader r(body);
        CHECK(r.u64() == static_cast<std::uint64_t>(i));
    }
    CHECK(at == buf.size() && buf == whole);
    sync_ns::wire::FrameHeader hdr;
    store_ns::Bytes body;
    bool got = true;
    CHECK(sync_ns::wire::pop_frame_at(buf, at, hdr, body, got).is_ok() && !got);
    buf.insert(buf.end(), 20, 0xA5);
    CHECK(!sync_ns::wire::pop_frame_at(buf, at, hdr, body, got).is_ok());
}

// A wire-1 window's handover (no epoch) restored into this window: its lineage goes on with
// epoch 0 and wire-1 frames, so the command it had pending, which already ran (its ack was lost),
// is answered from the server's session and not run again; the next command runs.
void test_wire1_window_handover_keeps_its_lineage() {
    const sync_ns::SyncVersion v1{1, 0, 1};
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "wire1-handover", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair ch;
    std::vector<std::string> ran;
    sync_ns::ServerSync srv(*store, ch.server_side());
    srv.set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
        ran.push_back(str_of(cmd.payload));
        auto pst = tx.put("cmds", std::to_string(ran.size()), cmd.payload);
        if (!pst.is_ok()) return pst;
        r.accepted = true;
        return store_ns::Status::ok();
    });
    CHECK(srv.start().is_ok());
    {
        store_ns::Writer w;
        w.str("old-win");
        w.u64(0);
        w.u64(0);
        w.u8(0);
        ch.inject_window_to_server(sync_ns::kChannelState,
                                   sync_ns::wire::encode_frame(v1, sync_ns::wire::MsgType::WindowHello, w.out()));
        store_ns::Writer c;
        c.str("old-win");
        c.u64(1);
        c.str("op");
        c.bytes(bytes_of("c1"));
        ch.inject_window_to_server(sync_ns::kChannelCmd,
                                   sync_ns::wire::encode_frame(v1, sync_ns::wire::MsgType::Command, c.out()));
    }
    CHECK(srv.tick().is_ok());
    CHECK((ran == std::vector<std::string>{"c1"}));
    ch.drop_channel_queues(sync_ns::kChannelCmd);    // c1's ack is lost
    ch.drop_channel_queues(sync_ns::kChannelState);
    // The wire-1 window's handover, in the wire-1 layout (no epoch tail), with c1 still pending.
    store_ns::Writer hw;
    hw.u32(sync_ns::wire::kHandoverMagic);
    sync_ns::wire::write_version(hw, v1);
    hw.str("old-win");
    hw.u64(0);
    hw.u64(1);
    hw.u32(0);
    hw.u32(0);
    hw.u32(1);
    hw.str("old-win");
    hw.u64(1);
    hw.str("op");
    hw.bytes(bytes_of("c1"));
    hw.u32(0);
    hw.u32(store_ns::crc32c(hw.out()));
    sync_ns::WindowSync win(ch.window_side());
    CHECK(win.restore_handover(hw.out()).is_ok());
    CHECK(win.client_epoch() == 0 && win.client_id() == "old-win");
    win.on_link_reconnected();
    pump(srv, win);
    auto acks = win.take_command_results();
    CHECK(acks.size() == 1 && acks[0].cmd_seq == 1 && acks[0].accepted);
    CHECK((ran == std::vector<std::string>{"c1"}));
    CHECK(win.send_command("op", bytes_of("c2"), nullptr).is_ok());
    pump(srv, win);
    acks = win.take_command_results();
    CHECK(acks.size() == 1 && acks[0].cmd_seq == 2 && acks[0].accepted);
    CHECK((ran == std::vector<std::string>{"c1", "c2"}));
    CHECK(store->list(sync_ns::kSyncDedupKind).empty());  // wire-1 dedup stays in memory, as it was
    srv.stop();
}

// Round 4 review, finding 2: a send that fails while the server answers the hello (the link's
// queue full, which the held commands' backpressure makes reachable) must lose nothing. Byte bound
// below one command, a3 held, a4 stalls sync.cmd, and the first send of the hello's reply on sync.state is
// refused: every one of a3..a7 still runs exactly once.
void review_r4_hello_reply_send_fails_once() {
    r3::HeldSetup h;
    h.sopt.max_parked_bytes_per_client = 1;  // one held, the next stalls sync.cmd
    h.start("r4-hello-send-fails");
    h.flaky->fail_next[sync_ns::kChannelState] = 1;
    h.finish(*h.srv);
    CHECK(h.flaky->refused == 1);
    h.srv->stop();
}

// Round 4 review, finding 2, the window's half: its tick reads sync.state even while its own
// command send is refused, so the two directions cannot hold each other up.
void review_r4_window_reads_state_while_cmd_send_fails() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "r4-window-reads", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair ch;
    FlakyTransport wside(ch.window_side());
    sync_ns::ServerSync srv(*store, ch.server_side());
    int executions = 0;
    srv.set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
        ++executions;
        auto pst = tx.put("cmds", std::to_string(cmd.cmd_seq), cmd.payload);
        if (!pst.is_ok()) return pst;
        r.accepted = true;
        return store_ns::Status::ok();
    });
    CHECK(srv.start().is_ok());
    sync_ns::WindowSync win(wside);
    pump(srv, win);
    wside.refuse_all[sync_ns::kChannelCmd] = true;
    (void)win.send_command("op", bytes_of("x"), nullptr);  // refused by the full queue: stays pending
    CHECK(store->transact([&](store_ns::Transaction& tx) { return tx.put("notes", "late", bytes_of("v")); }).is_ok());
    CHECK(srv.tick().is_ok());
    (void)win.tick();
    CHECK(win.get("notes", "late").has_value());
    CHECK(win.pending_command_count() == 1);
    CHECK(executions == 0);
    wside.refuse_all[sync_ns::kChannelCmd] = false;
    pump(srv, win);
    CHECK(executions == 1);
    auto acks = win.take_command_results();
    CHECK(acks.size() == 1 && acks[0].cmd_seq == 1 && acks[0].accepted);
    srv.stop();
}

// Round 4 review, finding 1: a wire-1 window on a wire-2 server, beside a wire-2 window whose
// commands leave dedup-only transactions (drained marks) in the store. The reader below takes the
// server's bytes exactly as base WindowSync does (8995092 window_sync.cpp: a snapshot, or a
// DeltaBatch only when prev == applied and tx == prev + 1, else a ResyncRequest). It must reach
// the store's head with every record, and never need a resync.
namespace r4 {
struct BaseWindowReader {
    BaseWindowReader(sync_ns::ChannelTransport& tr, std::string cid) : t(tr), id(std::move(cid)) {}
    sync_ns::ChannelTransport& t;
    std::string id;
    const sync_ns::SyncVersion v1{1, 0, 1};
    std::uint64_t applied = 0;
    std::map<std::string, std::string> recs;  // "kind/key" -> value
    std::map<std::string, std::string> staging;
    std::uint64_t snap_seq = 0;
    int resyncs = 0;
    std::vector<std::uint8_t> buf;

    void send(sync_ns::wire::MsgType type, const store_ns::Bytes& body) {
        store_ns::Bytes f = sync_ns::wire::encode_frame(v1, type, body);
        CHECK(t.send(sync_ns::kChannelState, f.data(), f.size()).is_ok());
    }
    void hello() {
        store_ns::Writer w;
        w.str(id);
        w.u64(applied);
        w.u64(0);
        w.u8(0);
        send(sync_ns::wire::MsgType::WindowHello, w.out());
    }
    void pump() {
        std::uint8_t tmp[65536];
        std::size_t got = 0;
        do {
            CHECK(t.receive(sync_ns::kChannelState, tmp, sizeof(tmp), got).is_ok());
            buf.insert(buf.end(), tmp, tmp + got);
        } while (got > 0);
        for (;;) {
            sync_ns::wire::FrameHeader hdr;
            store_ns::Bytes body;
            bool ok_f = false;
            CHECK(sync_ns::wire::pop_frame(buf, hdr, body, ok_f).is_ok());
            if (!ok_f) break;
            CHECK(sync_ns::SyncVersion::compatible(v1, hdr.version));
            store_ns::Reader r(body);
            if (hdr.type == sync_ns::wire::MsgType::SnapshotBegin) {
                snap_seq = r.u64();
                staging.clear();
            } else if (hdr.type == sync_ns::wire::MsgType::SnapshotChunk) {
                (void)r.u64();
                (void)r.u32();
                const std::uint32_t n = r.u32();
                for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
                    std::string k = r.str();
                    k += "/" + r.str();
                    (void)r.u64();
                    (void)r.u16();
                    (void)r.u16();
                    (void)r.u16();
                    staging[k] = str_of(r.bytes());
                }
                CHECK(r.ok() && r.done());
            } else if (hdr.type == sync_ns::wire::MsgType::SnapshotEnd) {
                recs = staging;
                applied = snap_seq;
            } else if (hdr.type == sync_ns::wire::MsgType::DeltaBatch) {
                const std::uint64_t prev = r.u64();
                const std::uint64_t tx = r.u64();
                const std::uint32_t n = r.u32();
                std::map<std::string, std::string> puts;
                std::vector<std::string> erases;
                for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
                    const auto op = static_cast<store_ns::HistoryOp>(r.u8());
                    std::string k = r.str();
                    k += "/" + r.str();
                    if (op == store_ns::HistoryOp::Put) {
                        (void)r.u64();
                        (void)r.u16();
                        (void)r.u16();
                        (void)r.u16();
                        puts[k] = str_of(r.bytes());
                    } else {
                        erases.push_back(k);
                    }
                }
                CHECK(r.ok() && r.done());
                if (tx <= applied) continue;
                if (prev != applied || tx != prev + 1) {
                    ++resyncs;
                    store_ns::Writer w;
                    w.str(id);
                    w.u64(applied);
                    send(sync_ns::wire::MsgType::ResyncRequest, w.out());
                    continue;
                }
                for (auto& [k, v] : puts) recs[k] = v;
                for (auto& k : erases) recs.erase(k);
                applied = tx;
            }
        }
    }
};
}  // namespace r4

void review_r4_wire1_window_steps_through_dedup_only_txs() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "r4-wire1-dedup", store_ns::OpenOptions{}, store).is_ok());
    CHECK(store->transact([&](store_ns::Transaction& tx) { return tx.put("notes", "n0", bytes_of("x")); }).is_ok());
    sync_ns::MemoryChannelPair cha;  // the wire-1 window's connection
    sync_ns::MemoryChannelPair chb;  // the wire-2 window's
    sync_ns::ServerSync srva(*store, cha.server_side());
    sync_ns::ServerSync srvb(*store, chb.server_side());
    srvb.set_command_handler([&](const sync_ns::SyncCommand& cmd, store_ns::Transaction& tx, sync_ns::CommandResult& r) {
        auto pst = tx.put("cmds", std::to_string(cmd.cmd_seq), cmd.payload);
        if (!pst.is_ok()) return pst;
        r.accepted = true;
        return store_ns::Status::ok();
    });
    CHECK(srva.start().is_ok());
    CHECK(srvb.start().is_ok());
    r4::BaseWindowReader old(cha.window_side(), "old-1");
    old.hello();
    CHECK(srva.tick().is_ok());
    old.pump();
    CHECK(old.applied == store->seq());
    sync_ns::WindowSync w(chb.window_side());
    pump(srvb, w);
    CHECK(w.send_command("op", bytes_of("c1"), nullptr).is_ok());
    pump(srvb, w);
    CHECK(w.send_command("op", bytes_of("c2"), nullptr).is_ok());
    pump(srvb, w);
    CHECK(w.take_command_results().size() == 2);
    // The store now holds dedup-only transactions (the drained marks) between the commands'.
    std::vector<store_ns::WatchEvent> evs;
    CHECK(store->poll_watches(old.applied, evs).is_ok());
    std::map<std::uint64_t, bool> visible;
    for (const auto& ev : evs) visible[ev.tx_seq] = visible[ev.tx_seq] || ev.kind != sync_ns::kSyncDedupKind;
    int dedup_only = 0;
    for (const auto& [tx, vis] : visible) dedup_only += vis ? 0 : 1;
    CHECK(dedup_only >= 1);
    for (int i = 0; i < 4; ++i) {
        CHECK(srva.tick().is_ok());
        old.pump();
    }
    CHECK(old.resyncs == 0);
    CHECK(old.applied == store->seq());
    CHECK(old.recs.count("cmds/1") == 1 && old.recs.count("cmds/2") == 1 && old.recs.count("notes/n0") == 1);
    CHECK(old.recs.size() == 3);
    srva.stop();
    srvb.stop();
}

void test_window_client_id_unique_by_default() {
    sync_ns::MemoryChannelPair ch;
    sync_ns::WindowSync w1(ch.window_side());
    sync_ns::WindowSync w2(ch.window_side());
    CHECK(!w1.client_id().empty() && w1.client_id().rfind("window-", 0) == 0);
    CHECK(w1.client_id() != w2.client_id());
}

// Round 5 review: the sync.state outbox. A peer whose sync.state the link refuses for good keeps
// saying hello (force_resync), 25 at a time, over a 200 KB store. The server reads no hello or
// resync request while sync.state frames wait, so it queues one snapshot, not one per hello.
namespace r5 {
struct StuckReader {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    sync_ns::MemoryChannelPair ch;
    std::unique_ptr<FlakyTransport> flaky;
    std::unique_ptr<sync_ns::ServerSync> srv;
    explicit StuckReader(const char* name, std::size_t max_outbox_bytes) {
        CHECK(store_ns::Store::open(fs, name, store_ns::OpenOptions{}, store).is_ok());
        const std::string big(4096, 'r');
        for (int i = 0; i < 50; ++i) {
            CHECK(store->transact([&](store_ns::Transaction& tx) {
                return tx.put("cards", "c" + std::to_string(i), bytes_of(big));
            }).is_ok());
        }
        flaky = std::make_unique<FlakyTransport>(ch.server_side());
        flaky->refuse_all[sync_ns::kChannelState] = true;
        sync_ns::ServerOptions so;
        so.max_outbox_bytes = max_outbox_bytes;
        srv = std::make_unique<sync_ns::ServerSync>(*store, *flaky, so);
        CHECK(srv->start().is_ok());
    }
    void hello() {
        store_ns::Writer w;
        w.str("stuck-reader");
        w.u64(0);
        w.u64(0);
        w.u8(1);  // force_resync
        w.u64(41);
        ch.inject_window_to_server(sync_ns::kChannelState,
                                   sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, sync_ns::wire::MsgType::WindowHello, w.out()));
    }
};
}  // namespace r5

void review_r5_refused_state_hellos_keep_outbox_bounded() {
    r5::StuckReader r("r5-stuck-reader", 256u * 1024u * 1024u);
    std::size_t first = 0;
    for (int round = 0; round < 4; ++round) {
        for (int i = 0; i < 25; ++i) r.hello();
        CHECK(r.srv->tick().is_ok());
        if (round == 0) first = r.srv->outbox_bytes();
        CHECK(r.srv->outbox_bytes() == first);
    }
    CHECK(first > 200u * 1024u && first < 2u * 200u * 1024u);  // one snapshot of the 200 KB store
    CHECK(r.srv->snapshots_sent() == 1);
    store_ns::Bytes ho;
    CHECK(r.srv->save_handover(ho).is_ok());
    CHECK(ho.size() < 2u * 200u * 1024u);
    CHECK(r.srv->links_dropped() == 0);
    // The window reads at last: the snapshot goes out, then the 99 hellos behind it are read.
    r.flaky->refuse_all[sync_ns::kChannelState] = false;
    CHECK(r.srv->tick().is_ok());
    CHECK(r.srv->outbox_bytes() == 0);
    r.srv->stop();
}

// Past max_outbox_bytes the server drops the link with the reason, forgets what it held for it,
// and a window on the next link gets everything.
void review_r5_outbox_past_cap_drops_link() {
    r5::StuckReader r("r5-outbox-cap", 64u * 1024u);
    r.hello();
    const sync_ns::Status st = r.srv->tick();
    CHECK(st.code == sync_ns::Code::Closed);
    CHECK(st.message.find("max_outbox_bytes=65536") != std::string::npos);
    CHECK(st.message.find("dropping the link") != std::string::npos);
    CHECK(r.srv->outbox_bytes() == 0);
    CHECK(r.srv->links_dropped() == 1);
    CHECK(r.ch.links_dropped() == 1 && r.ch.last_drop_reason() == st.message);
    r.flaky->refuse_all[sync_ns::kChannelState] = false;
    sync_ns::WindowSync win(r.ch.window_side());
    pump(*r.srv, win);
    for (int i = 0; i < 50; ++i) CHECK(win.get("cards", "c" + std::to_string(i)).has_value());
    CHECK(r.srv->links_dropped() == 1);
    r.srv->stop();
}

// Stop and stay stopped, the grey pip (app/common/stop_rule.h pendingShowsWork; v1 #1295, models/StopGrey.tla): once
// the person stops an AI, only what runs shows at work; what waits shows grey; the stop survives a restart and a state
// update, and only the person's prompt ends it.
void test_stop_grey_pip() {
    using sync_ns::Activity;
    sync_ns::PendingWaitLedger ledger;
    ledger.eager_notes_loaded = true;
    ledger.primary_sessions["stella"] = 1;
    ledger.open_sessions = {1};
    sync_ns::SessionActivityInputs in;
    in.session_id = 1;
    in.ai = "stella";
    in.stopped = true;

    // Pending only: grey (each of these is Busy or Working when not stopped).
    in.queued_prompts = true;
    CHECK(sync_ns::compute_activity(in, ledger) == Activity::Idle);
    in.queued_prompts = false;
    in.queued_wakeable_bus = true;
    CHECK(sync_ns::compute_activity(in, ledger) == Activity::Idle);
    in.queued_wakeable_bus = false;
    in.recovery_owed = true;
    CHECK(sync_ns::compute_activity(in, ledger) == Activity::Idle);
    in.recovery_owed = false;
    in.goal = "keep going";
    CHECK(sync_ns::compute_activity(in, ledger) == Activity::Idle);
    in.goal.clear();
    ledger.wakes.push_back({"wk-s", "stella", "stella", 0, 0, false, false});
    ledger.ownerships.push_back({"own-s", "stella", 0, "bench", false});
    CHECK(sync_ns::compute_activity(in, ledger) == Activity::Idle);
    CHECK(!sync_ns::has_active_trying(in));
    in.stopped = false;
    CHECK(sync_ns::compute_activity(in, ledger) == Activity::Working);  // the same waits, not stopped: at work
    in.stopped = true;

    // What runs shows, stopped or not: a turn, a sub-agent, a starting driver, a running nexus_ssh job.
    in.open_turn = true;
    CHECK(sync_ns::compute_activity(in, ledger) == Activity::Busy);
    in.open_turn = false;
    in.child_agents = 1;
    CHECK(sync_ns::compute_activity(in, ledger) == Activity::Working);
    in.child_agents = 0;
    in.driver_starting = true;
    CHECK(sync_ns::compute_activity(in, ledger) == Activity::Busy);
    in.driver_starting = false;
    ledger.ssh_jobs.push_back({"ssh-s", 1, false, false});
    CHECK(sync_ns::compute_activity(in, ledger) == Activity::Working);
    ledger.ssh_jobs.back().finished = true;  // finished, not collected: only pending now
    CHECK(sync_ns::compute_activity(in, ledger) == Activity::Idle);
    // Down stays down.
    in.crashed = true;
    CHECK(sync_ns::compute_activity(in, ledger) == Activity::Down);

    // The engine: blank_slate stops every session of the AI, drops its self-wakes and declarations, and survives.
    auto dir = std::filesystem::current_path() / "a10_sync_stop_grey";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    auto fs = store_ns::make_os_fs();
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(*fs, dir.string(), store_ns::OpenOptions{}, store).is_ok());
    auto engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(false).is_ok());
    CHECK(engine->register_session("alpha", 1, true).is_ok());
    CHECK(engine->register_session("beta", 2, true).is_ok());
    CHECK(engine->schedule_wake({"wk-a", "alpha", "alpha", 0, 0, false, false}).is_ok());
    CHECK(engine->schedule_wake({"wk-b", "beta", "alpha", 0, 0, true, false}).is_ok());  // beta's, retrying
    CHECK(engine->declare_ownership({"own-a", "alpha", 0, "bench", false}).is_ok());
    sync_ns::SessionActivityInputs a;
    a.session_id = 1;
    a.ai = "alpha";
    a.queued_wakeable_bus = true;
    CHECK(engine->set_session_state(a).is_ok());
    CHECK(engine->activity_for(1) == Activity::Busy);

    CHECK(engine->blank_slate("alpha").is_ok());
    CHECK(engine->stopped("alpha") && !engine->stopped("beta"));
    CHECK(engine->activity_for(1) == Activity::Idle);  // grey although mail and a peer's wake wait
    CHECK(engine->set_session_state(a).is_ok());       // a state update (stopped = false) keeps the stop
    CHECK(engine->activity_for(1) == Activity::Idle);
    CHECK(engine->register_session("alpha", 3, false).is_ok());  // a new tab of a stopped AI is stopped
    CHECK(engine->record_for(3).has_value());
    CHECK(engine->stopped("alpha"));

    engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);  // a restart finds it stopped
    CHECK(engine->open(true).is_ok());
    CHECK(engine->stopped("alpha"));
    CHECK(engine->activity_for(1) == Activity::Idle);

    CHECK(engine->prompted_by_person("alpha").is_ok());
    CHECK(!engine->stopped("alpha"));
    CHECK(engine->activity_for(1) == Activity::Busy);  // the waiting mail shows again
    a.queued_wakeable_bus = false;
    CHECK(engine->set_session_state(a).is_ok());
    // alpha's own wake and declaration went with the stop; beta's retrying wake for alpha is kept: still at work.
    CHECK(engine->activity_for(1) == Activity::Working);
    CHECK(engine->mark_wake_delivered("wk-b").is_ok());
    CHECK(engine->activity_for(1) == Activity::Idle);

    // SessionActivityInputs::waiting (UnifiedServerEngine::project_driver) goes with blank_slate too, across a restart and
    // before that tab is polled again when the person prompts another tab of the AI.
    sync_ns::SessionActivityInputs waiting_tab;
    waiting_tab.session_id = 1;
    waiting_tab.ai = "alpha";
    waiting_tab.waiting = true;
    CHECK(engine->set_session_state(waiting_tab).is_ok());
    CHECK(engine->activity_for(1) == Activity::Working);
    CHECK(engine->blank_slate("alpha").is_ok());
    CHECK(engine->activity_for(1) == Activity::Idle);
    engine = std::make_unique<sync_ns::SessionCursorEngine>(*store);
    CHECK(engine->open(true).is_ok());
    CHECK(engine->prompted_by_person("alpha").is_ok());
    CHECK(engine->activity_for(1) == Activity::Idle);
    engine.reset();
    store.reset();
    std::filesystem::remove_all(dir);
}

// A window whose answers were lost with a link, with a new command behind the resent ones: the server
// holds more unreported acks than its bound, and drops the link at the new command. The window sends the
// lowest pending command alone on a new link, so every link delivers an answer.
// Sent all at once, every link dropped with the answers on it, for good (AppSync's resend-all witness).
static void test_lost_answers_over_the_ack_bound_are_recovered() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "ackprobe", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair ch;
    sync_ns::ServerOptions sopts;
    sopts.max_unreported_ack_bytes = 1000;  // each ack below keeps 32 + 400 bytes: the third passes it
    sync_ns::ServerSync srv(*store, ch.server_side(), sopts);
    std::map<std::uint64_t, int> ran;
    srv.set_command_handler([&](const sync_ns::SyncCommand& c, store_ns::Transaction&, sync_ns::CommandResult& r) {
        ++ran[c.cmd_seq];
        r.accepted = true;
        r.payload = bytes_of(std::string(400, 'p'));
        return store_ns::Status::ok();
    });
    CHECK(srv.start().is_ok());
    sync_ns::WindowOptions wopts;
    wopts.client_id = "win-probe";
    sync_ns::WindowSync win(ch.window_side(), wopts);
    for (int i = 0; i < 2; ++i) {
        CHECK(win.tick().is_ok());
        CHECK(srv.tick().is_ok());
    }
    constexpr std::uint64_t kCmds = 7;
    for (std::uint64_t i = 0; i < kCmds; ++i) CHECK(win.send_command("op", bytes_of("in"), nullptr).is_ok());
    int links = 0;
    for (int round = 0; round < 60 && win.pending_command_count() != 0; ++round) {
        if (srv.tick().code == sync_ns::Code::Closed) {
            ++links;
            win.on_link_reconnected();
        }
        CHECK(win.tick().is_ok());
    }
    CHECK(win.pending_command_count() == 0);  // every command answered, in a bounded number of rounds
    CHECK(links >= 1 && links <= static_cast<int>(kCmds));  // the bound was crossed; each link made progress
    CHECK(ran.size() == kCmds);
    for (const auto& [seq, n] : ran) CHECK(seq >= 1 && seq <= kCmds && n == 1);
    srv.stop();
    CHECK(store->close().is_ok());
}

int main(int argc, char** argv) {
    bool do_unit = true, do_func = true;
    if (argc > 1) {
        std::string a = argv[1];
        if (a == "--unit") do_func = false;
        else if (a == "--functional") do_unit = false;
    }
    if (do_unit) {
        test_initial_snapshot_chunking_and_live_deltas();
        test_peer_filter_on_wire();
        test_kind_filter_snapshot_delta_and_resume();
        test_outage_catchup_and_compaction_snapshot_fallback();
        test_a_snapshot_that_could_not_be_read_blanks_no_window();
        test_reconnect_supersedes_refused_resync();
        test_catch_up_mark();
        test_handover_zero_resync_and_idempotent_commands();
        test_lost_ack_command_only_handover();
        test_blobs_and_version_mismatch_refusals();
        test_blob_resolver_answers_now_or_later();
        test_a_window_tells_its_version();
        test_upload_chunks_and_answers();
        test_upload_fits_a_bounded_link();
        test_late_upload_answer_never_reaches_a_later_window();
        test_session_cursor_pending_waits();
        test_cursor_only_publishes_changed_sessions();
        test_stop_grey_pip();
        test_close_primary_never_wakes_a_closed_session();
        test_late_state_update_never_reopens_a_closed_session();
        test_failed_close_keeps_memory_and_disk_agreeing();
        test_failed_session_writes_keep_memory_and_disk_agreeing();
        test_open_writes_the_repaired_primary();
        test_session_meter_replication();
        test_config_dashboards();
        test_r243_seal_before_command_and_r245_knight_rider_cap();
        test_evicted_command_ack_spillover_and_refusal();
        test_v1_0_43_trying_is_blue_and_sibling_account_credits_clear();
        test_v1_0_44_passive_waits_out_of_credits_book_and_agents_sync();
        test_h1_server_restart_without_handover_accepts_commands();
        test_h2_window_restart_same_client_id_executes_new_commands();
        test_h1_dropped_ack_across_server_restart_executes_exactly_once();
        test_h2_connection_binding_blocks_hijack_and_foreign_hello();
        test_round3_corrupt_dedup_fails_closed();
        test_round3_dedup_never_leaks_to_snapshot_or_empty_delta();
        test_h1_command_lost_in_outage_runs_once_after_restart();
        test_h1_epochless_session_then_hello_runs_pending_command();
        test_handler_failure_rolls_back_and_consumes_seq_with_definite_failed();
        test_failed_refusal_dedup_sends_no_ack();
        test_failed_hello_watermark_sends_no_state();
        test_dedup_records_superseded_by_new_epoch();
        test_dedup_records_have_no_count();
        test_lost_answers_over_the_ack_bound_are_recovered();
        review_r1_cmd_before_hello_wedges();
        review_r2_superseded_rerun();
        test_cmd_read_before_hello_is_held_then_runs();
        test_dedup_cap_preserves_undrained_windows();
        test_window_client_id_unique_by_default();
        review_r3_old_window_lost_cmd_runs_once();
        review_r3_new_window_meets_old_server();
        review_r3_held_bound_two_every_cmd_once();
        review_r3_held_cmds_survive_server_swap();
        test_reconnect_discards_old_link_held_commands();
        review_r3_held_bound_by_bytes();
        test_a_ticks_share_is_time_too();
        test_frames_are_read_by_their_place();
        test_held_commands_have_no_count();
        test_wire1_window_handover_keeps_its_lineage();
        review_r4_hello_reply_send_fails_once();
        review_r4_window_reads_state_while_cmd_send_fails();
        review_r4_wire1_window_steps_through_dedup_only_txs();
        review_r5_refused_state_hellos_keep_outbox_bounded();
        review_r5_outbox_past_cap_drops_link();
    }
    if (do_func) {
        test_functional_posix_or_win32_store_sync();
        test_functional_session_cursor_restart_handover_and_sync();
    }
    if (g_checks.load() == 0) return 1;
    std::printf("sync: %d checks, 0 failed\n", g_checks.load());
    return 0;
}
