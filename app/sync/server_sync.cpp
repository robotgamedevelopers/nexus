#include "wire.h"
#include "../common/peer_question.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <limits>
#include <optional>

namespace nexus::app::sync {
namespace {

constexpr std::size_t kRxScratchBytes = 64u * 1024u;

bool is_internal_sync_kind(std::string_view kind) noexcept {
    return kind == kSyncDedupKind || kind == kKindPromptOutbox;
}

// Project a copy at the sync boundary. Never send the source row on a decode failure.
bool project_transcript(TranscriptView view, store::Bytes& value, bool text_only) {
    if (!text_only && view == TranscriptView::Full) return true;
    std::uint64_t sid = 0, open = 0;
    std::vector<SyncedTranscriptEntry> entries;
    if (!decode_synced_transcript(value, sid, open, entries)) return false;
    if (text_only) {
        // Resuming a flight connection needs the last finished person turn.
        // Never echo prompts, growing text, tool notices or autonomous turns.
        std::uint64_t last = 0;
        for (const auto& e : entries) {
            if (e.turn_id != open && !e.peer && e.kind == SyncedTranscriptKind::Person)
                last = e.turn_id;
        }
        entries.erase(std::remove_if(entries.begin(), entries.end(), [last](const auto& e) {
            return !last || e.turn_id != last || e.peer || !e.sealed || e.kind != SyncedTranscriptKind::Ai;
        }), entries.end());
        value = encode_synced_transcript(sid, open, entries);
        return true;
    }
    std::size_t kept = 0;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        auto& e = entries[i];
        if (e.peer) {
            if (e.kind == SyncedTranscriptKind::Person) continue; // incoming bus prompt
            if (view == TranscriptView::FoldPeers && e.kind == SyncedTranscriptKind::Ai) {
                const bool last = i + 1 == entries.size() || entries[i + 1].turn_id != e.turn_id;
                if (!last || !e.sealed || e.turn_id == open || !peer_question(e.text)) continue;
            }
        }
        if (kept != i) entries[kept] = std::move(e);
        ++kept;
    }
    entries.resize(kept);
    value = encode_synced_transcript(sid, open, entries);
    return true;
}

std::string dedup_store_key(const std::string& client_id, std::uint64_t epoch) {
    return client_id + "#" + std::to_string(epoch);
}

std::optional<std::pair<std::string, std::uint64_t>> parse_dedup_store_key(const std::string& key) {
    const std::size_t hash = key.rfind('#');
    if (hash == std::string::npos || hash == 0 || hash + 1 >= key.size()) return std::nullopt;
    std::uint64_t epoch = 0;
    const char* begin = key.data() + hash + 1;
    const char* end = key.data() + key.size();
    const auto [ptr, ec] = std::from_chars(begin, end, epoch);
    if (ec != std::errc{} || ptr != end) return std::nullopt;
    return std::make_pair(key.substr(0, hash), epoch);
}


// A handover that carries a lazy snapshot cursor sets min_reader_major to
// kServerHandoverCursorReader. Older blobs stay on the caller's version and use compatible().
bool server_handover_readable(const SyncVersion& local, const SyncVersion& blob) {
    if (blob.min_reader_major > kServerHandoverCursorReader) return false;
    if (blob.min_reader_major == kServerHandoverCursorReader) {
        return blob.wire_major <= local.wire_major && blob.wire_major >= local.min_reader_major;
    }
    return SyncVersion::compatible(local, blob);
}

void write_schema(store::Writer& w, const store::SchemaVersion& sv) {
    w.u16(sv.major);
    w.u16(sv.minor);
    w.u16(sv.min_reader_major);
}

}  // namespace

ServerSync::ServerSync(store::Store& store, ChannelTransport& transport, ServerOptions opts)
    : store_(store), transport_(transport), opts_(std::move(opts)) {}

ServerSync::~ServerSync() { stop(); }

void ServerSync::set_command_handler(CommandHandler handler) {
    std::lock_guard<std::mutex> g(mu_);
    cmd_handler_ = std::move(handler);
}

Status ServerSync::bind_connection(std::uint64_t conn_id, const std::string& client_id) {
    if (conn_id == 0 || client_id.empty()) {
        return Status::make(Code::Refused, "invalid connection binding");
    }
    std::lock_guard<std::mutex> g(mu_);
    if (auto cit = conn_to_client_.find(conn_id); cit != conn_to_client_.end() && cit->second != client_id) {
        return Status::make(Code::Refused, "connection already bound to a different client_id");
    }
    if (auto lit = live_client_to_conn_.find(client_id); lit != live_client_to_conn_.end() && lit->second != conn_id) {
        return Status::make(Code::Refused, "client_id already bound to another live connection");
    }
    conn_to_client_[conn_id] = client_id;
    live_client_to_conn_[client_id] = conn_id;
    return Status::ok();
}

void ServerSync::unbind_connection(std::uint64_t conn_id) {
    std::lock_guard<std::mutex> g(mu_);
    if (conn_id && buffered_conn_id_ == conn_id) clear_link_buffers_unlocked();
    auto it = conn_to_client_.find(conn_id);
    if (it != conn_to_client_.end()) {
        auto lit = live_client_to_conn_.find(it->second);
        if (lit != live_client_to_conn_.end() && lit->second == conn_id) {
            live_client_to_conn_.erase(lit);
        }
        conn_to_client_.erase(it);
    }
}

void ServerSync::set_active_connection(std::uint64_t conn_id) {
    std::lock_guard<std::mutex> g(mu_);
    active_conn_id_ = (conn_id == 0) ? 1ULL : conn_id;
}

std::uint64_t ServerSync::current_link_unlocked() const {
    if (const auto id = transport_.connection_id()) return id;
    return active_conn_id_ ? active_conn_id_ : 1;
}

Status ServerSync::check_and_bind_connection_unlocked(const std::string& client_id) {
    if (client_id.empty()) return Status::make(Code::Refused, "empty client_id");
    const std::uint64_t conn_id = current_link_unlocked();
    if (auto cit = conn_to_client_.find(conn_id); cit != conn_to_client_.end()) {
        if (cit->second != client_id) {
            emit_sync_error(Code::Refused, "client_id mismatch on bound connection");
            return Status::make(Code::Refused, "client_id mismatch on bound connection");
        }
    }
    if (auto lit = live_client_to_conn_.find(client_id); lit != live_client_to_conn_.end()) {
        if (lit->second != conn_id) {
            emit_sync_error(Code::Refused, "client_id already bound to another live connection");
            return Status::make(Code::Refused, "client_id already bound to another live connection");
        }
    }
    conn_to_client_[conn_id] = client_id;
    live_client_to_conn_[client_id] = conn_id;
    return Status::ok();
}

store::Bytes ServerSync::encode_dedup_record(const ClientSession& client) const {
    store::Writer w;
    w.str(client.client_id);
    w.u64(client.client_epoch);
    w.u64(client.last_cmd_seq);
    w.u32(static_cast<std::uint32_t>(client.spillover_acks.size() + client.recent_acks.size()));
    for (const auto& ack : client.spillover_acks) {
        w.u64(ack.cmd_seq);
        w.u8(ack.accepted ? 1 : 0);
        w.u32(ack.code);
        w.bytes(ack.payload);
    }
    for (const auto& ack : client.recent_acks) {
        w.u64(ack.cmd_seq);
        w.u8(ack.accepted ? 1 : 0);
        w.u32(ack.code);
        w.bytes(ack.payload);
    }
    w.u64(client.touch);
    w.u64(client.drained);
    return w.take();
}

bool ServerSync::decode_dedup_record(store::ByteSpan data, ClientSession& out) const {
    store::Reader r(data);
    out.client_id = r.str();
    out.client_epoch = r.u64();
    out.last_cmd_seq = r.u64();
    out.recent_acks.clear();
    out.spillover_acks.clear();
    const std::uint32_t ac = r.u32();
    for (std::uint32_t i = 0; i < ac && r.ok(); ++i) {
        CommandResult res;
        res.cmd_seq = r.u64();
        res.accepted = r.u8() != 0;
        res.code = r.u32();
        res.payload = r.bytes();
        out.recent_acks.push_back(std::move(res));
        while (out.recent_acks.size() > opts_.max_cmd_history_per_client) {
            CommandResult ev = std::move(out.recent_acks.front());
            out.recent_acks.pop_front();
            if (opts_.max_spillover_acks_per_client > 0) {
                out.spillover_acks.push_back(std::move(ev));
                while (out.spillover_acks.size() > opts_.max_spillover_acks_per_client) {
                    out.spillover_acks.pop_front();
                }
            }
        }
    }
    out.touch = r.u64();
    out.drained = r.u64();
    return r.ok() && r.done() && !out.client_id.empty();
}

void ServerSync::load_durable_dedup_unlocked() {
    durable_dedup_.clear();
    corrupt_dedup_.clear();
    corrupt_dedup_unparseable_ = false;
    for (const auto& rec : store_.list(kSyncDedupKind)) {
        ClientSession cs;
        if (decode_dedup_record(rec.value, cs) && dedup_store_key(cs.client_id, cs.client_epoch) == rec.key) {
            touch_clock_ = std::max(touch_clock_, cs.touch);
            durable_dedup_[{cs.client_id, cs.client_epoch}] = std::move(cs);
        } else {
            if (auto parsed = parse_dedup_store_key(rec.key); parsed.has_value()) {
                corrupt_dedup_.insert(*parsed);
            } else {
                corrupt_dedup_unparseable_ = true;
            }
            std::fprintf(stderr, "ServerSync: corrupt durable dedup record for key '%s'; failing closed\n",
                         rec.key.c_str());
        }
    }
}

bool ServerSync::is_dedup_corrupt_unlocked(const std::string& client_id, std::uint64_t epoch) const {
    return corrupt_dedup_unparseable_ || corrupt_dedup_.count({client_id, epoch}) > 0;
}

bool ServerSync::hydrate_from_durable_unlocked(ClientSession& client, const std::string& client_id,
                                               std::uint64_t epoch) {
    if (epoch == 0) return false;  // a wire-1 window (no epoch): dedup in memory only, as wire 1 had it
    auto it = durable_dedup_.find({client_id, epoch});
    if (it == durable_dedup_.end()) return false;
    client.client_id = client_id;
    client.client_epoch = epoch;
    client.last_cmd_seq = it->second.last_cmd_seq;
    client.recent_acks = it->second.recent_acks;
    client.spillover_acks = it->second.spillover_acks;
    client.touch = it->second.touch;
    client.drained = it->second.drained;
    return true;
}

namespace {
bool is_drained(std::uint64_t drained, std::uint64_t last_cmd_seq) { return drained >= last_cmd_seq; }

void trim_acks_at_or_below(std::deque<CommandResult>& acks, std::uint64_t watermark) {
    acks.erase(std::remove_if(acks.begin(), acks.end(),
                              [watermark](const CommandResult& a) { return a.cmd_seq <= watermark; }),
               acks.end());
}
}  // namespace

// Bind a session to the epoch a hello or command names. A session already on this epoch (or a
// legacy epoch-less frame on a live session) keeps its in-memory state. Anything else (a session
// new to this server, a new window incarnation, or a session first made without an epoch, such as
// by a ResyncRequest) starts from nothing and takes the durable record for this epoch. A hello
// then applies its watermark (apply_watermark_unlocked) whether the epoch is new or not, so a
// command that entered the epoch first never hides the watermark. Returns true when (re)entered.
bool ServerSync::enter_epoch_unlocked(ClientSession& client, const std::string& client_id, std::uint64_t epoch,
                                      std::optional<std::uint64_t> acked_claim) {
    const bool same = client.initialized && (epoch == 0 || client.client_epoch == epoch);
    client.client_id = client_id;
    client.initialized = true;
    if (!same) {
        client.client_epoch = epoch;
        client.last_cmd_seq = 0;
        client.recent_acks.clear();
        client.spillover_acks.clear();
        client.touch = 0;
        client.drained = 0;
        if (stream_client_ == client_id) stream_client_.clear();
        client.hello_seen = false;
        client.parked.clear();
        client.parked_bytes = 0;
        (void)hydrate_from_durable_unlocked(client, client_id, epoch);
    }
    if (acked_claim.has_value()) apply_watermark_unlocked(client, *acked_claim);
    return !same;
}

// The window's acked watermark: every seq at or below it has had its outcome delivered and is
// never sent again. So the server may resume at max(last_cmd_seq, watermark) (never re-running a
// command and never skipping a pending one), drop the acks at or below it, and count the record
// drained up to it. When that makes the record fully drained, the record is written so the mark
// survives a restart and the record can be erased (write_dedup_unlocked).
void ServerSync::apply_watermark_unlocked(ClientSession& client, std::uint64_t watermark) {
    if (client.client_epoch == 0) return;  // only a wire-2 window has a watermark
    if (is_dedup_corrupt_unlocked(client.client_id, client.client_epoch)) return;
    if (watermark > client.last_cmd_seq) client.last_cmd_seq = watermark;
    if (watermark <= client.drained) return;
    const bool was_drained = is_drained(client.drained, client.last_cmd_seq);
    client.drained = watermark;
    trim_acks_at_or_below(client.recent_acks, watermark);
    trim_acks_at_or_below(client.spillover_acks, watermark);
    const std::pair<std::string, std::uint64_t> key{client.client_id, client.client_epoch};
    if (!was_drained && is_drained(client.drained, client.last_cmd_seq) && durable_dedup_.count(key) > 0) {
        ClientSession next_cs = client;
        std::vector<std::pair<std::string, std::uint64_t>> dropped;
        store::Status st = store_.transact([&](store::Transaction& tx) -> store::Status {
            return write_dedup_unlocked(tx, next_cs, dropped);
        });
        if (st.is_ok()) {
            client.touch = next_cs.touch;
            commit_dedup_unlocked(next_cs, dropped);
        }
    }
}

// Stage the durable dedup record for this epoch. Prune drained older epochs and
// trim acknowledged outcomes from undrained older epochs. Past the soft cap,
// remove the least recently written drained records. Disconnected windows can
// still replay unacknowledged commands, so their records must survive restart.
// A wire-1 session (epoch 0) has no durable record.
store::Status ServerSync::write_dedup_unlocked(store::Transaction& tx, ClientSession& cs,
                                               std::vector<std::pair<std::string, std::uint64_t>>& dropped) {
    dropped.clear();
    if (cs.client_epoch == 0) return store::Status::ok();
    const std::pair<std::string, std::uint64_t> self{cs.client_id, cs.client_epoch};
    for (auto it = durable_dedup_.lower_bound({cs.client_id, 0});
         it != durable_dedup_.end() && it->first.first == cs.client_id; ++it) {
        if (it->first == self) continue;
        const ClientSession& old = it->second;
        if (is_drained(old.drained, old.last_cmd_seq)) {
            dropped.push_back(it->first);
            continue;
        }
        ClientSession trimmed = old;
        trim_acks_at_or_below(trimmed.recent_acks, trimmed.drained);
        trim_acks_at_or_below(trimmed.spillover_acks, trimmed.drained);
        if (trimmed.recent_acks.size() + trimmed.spillover_acks.size() !=
            old.recent_acks.size() + old.spillover_acks.size()) {
            store::Status ps = tx.put(kSyncDedupKind, dedup_store_key(old.client_id, old.client_epoch),
                                      encode_dedup_record(trimmed));
            if (!ps.is_ok()) return ps;
            // The cache takes the trim now. Should this tx abort, the store keeps acks the cache
            // lacks, all at or below the drained mark, which are never asked for again.
            it->second = std::move(trimmed);
        }
    }
    const std::size_t cap = opts_.max_durable_dedup_records;
    std::size_t kept = durable_dedup_.size() - dropped.size() + (durable_dedup_.count(self) ? 0 : 1);
    if (cap > 0 && kept > cap) {
        std::vector<std::pair<std::uint64_t, std::pair<std::string, std::uint64_t>>> by_age;
        for (const auto& [k, rec] : durable_dedup_) {
            if (k == self || k.first == cs.client_id) continue;
            if (!is_drained(rec.drained, rec.last_cmd_seq)) continue;
            by_age.push_back({rec.touch, k});
        }
        std::sort(by_age.begin(), by_age.end());
        for (std::size_t i = 0; i < by_age.size() && kept > cap; ++i, --kept) dropped.push_back(by_age[i].second);
        if (kept > cap) {
            if (dedup_cap_overflows_++ == 0) {
                std::fprintf(stderr, "ServerSync: %zu dedup records exceed "
                             "max_durable_dedup_records=%zu; keeping them\n", kept, cap);
            }
        }
    }
    for (const auto& k : dropped) {
        store::Status es = tx.erase(kSyncDedupKind, dedup_store_key(k.first, k.second));
        if (!es.is_ok()) return es;
    }
    cs.touch = ++touch_clock_;
    return tx.put(kSyncDedupKind, dedup_store_key(cs.client_id, cs.client_epoch), encode_dedup_record(cs));
}

void ServerSync::commit_dedup_unlocked(const ClientSession& cs,
                                       const std::vector<std::pair<std::string, std::uint64_t>>& dropped) {
    if (cs.client_epoch == 0) return;
    for (const auto& k : dropped) durable_dedup_.erase(k);
    durable_dedup_[{cs.client_id, cs.client_epoch}] = cs;
}

void ServerSync::observe(SyncStep step, std::uint64_t seq, std::uint64_t cmd_seq, std::size_t count) {
    if (opts_.observer) opts_.observer->on_step({step, seq, cmd_seq, count});
}

bool ServerSync::visible_kind(std::string_view kind) const {
    if (!opts_.text_session.empty() && kind != kKindSessionTranscript) return false;
    return !is_internal_sync_kind(kind) && (!opts_.expose_kind || opts_.expose_kind(kind));
}

Status ServerSync::start() {
    std::lock_guard<std::mutex> g(mu_);
    if (started_) return Status::ok();
    {
        std::lock_guard<std::mutex> kg(kinds_mu_);
        for (const auto& [k, v] : store_.disk_kinds()) {
            (void)v;
            if (visible_kind(k)) known_kinds_.insert(k);
        }
    }
    watcher_id_ = store_.watch(store::WatchFilter{}, [this](const store::WatchBatch& batch) {
        std::lock_guard<std::mutex> kg(kinds_mu_);
        for (const auto& ev : batch.events) {
            if (visible_kind(ev.kind)) known_kinds_.insert(ev.kind);
        }
    });
    load_durable_dedup_unlocked();
    started_ = true;
    return Status::ok();
}

void ServerSync::stop() {
    store::WatcherId wid = 0;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (!started_) return;
        wid = watcher_id_;
        watcher_id_ = 0;
        started_ = false;
        conn_to_client_.clear();
        live_client_to_conn_.clear();
        clear_link_buffers_unlocked();
    }
    if (wid != 0) store_.unwatch(wid);
}

Status ServerSync::put_blob(const std::string& blob_id, store::ByteSpan data) {
    if (blob_id.empty()) return Status::make(Code::Refused, "empty blob_id");
    store::Bytes copy(data.begin(), data.end());
    std::lock_guard<std::mutex> g(mu_);  // the outbox is the server's, under mu_
    blobs_[blob_id] = copy;
    bool any_peer = false;
    for (const auto& [id, cs] : clients_) {
        (void)id;
        any_peer = any_peer || cs.initialized;
    }
    if (any_peer) return send_blob_payload(blob_id, copy);
    return Status::ok();
}

void ServerSync::emit_sync_error(Code code, const std::string& msg) {
    store::Writer w;
    w.u32(static_cast<std::uint32_t>(code));
    w.str(msg);
    store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::SyncError, w.out());
    send_frame_unlocked(kChannelState, std::move(frame));
}

// Lazy snapshot: one staged frame and a key cursor. The whole state is never copied into
// snapshot memory. Changed keys are read from store history at snap_seq; a trimmed history
// restarts the cursor at the new head. Already-queued frames stay a prefix (a new Begin
// resets the window).
Status ServerSync::send_snapshot(ClientSession& client) {
    if (snapshot_.open) return Status::ok();
    client.last_transcript.reset();
    snapshot_ = {};
    snapshot_.open = true;
    snapshot_.client_id = client.client_id;
    snapshot_.snap_seq = store_.seq();
    snapshot_.phase = SnapshotCursor::Phase::Begin;
    snapshot_.before_first = true;
    snapshot_.hist_from = snapshot_.snap_seq;
    snap_stage_.reset();
    return admit_snapshot_unlocked();
}

std::size_t ServerSync::snapshot_reserve_unlocked() const {
    const std::size_t chunk = opts_.max_chunk_bytes > 0 ? opts_.max_chunk_bytes : kDefaultChunkBytes;
    std::size_t reserve = chunk * 4;
    if (opts_.max_outbox_bytes == 0) return 0;
    if (reserve >= opts_.max_outbox_bytes) {
        reserve = std::max<std::size_t>(1, opts_.max_outbox_bytes / 4);
    }
    return reserve;
}

std::size_t ServerSync::snapshot_admit_limit_unlocked() const {
    if (opts_.max_outbox_bytes == 0) return std::numeric_limits<std::size_t>::max();
    return opts_.max_outbox_bytes - snapshot_reserve_unlocked();
}

void ServerSync::restart_snapshot_unlocked() {
    const std::string client = snapshot_.client_id;
    snapshot_ = {};
    snapshot_.open = true;
    snapshot_.client_id = client;
    snapshot_.snap_seq = store_.seq();
    snapshot_.phase = SnapshotCursor::Phase::Begin;
    snapshot_.before_first = true;
    snapshot_.hist_from = snapshot_.snap_seq;
    snap_stage_.reset();
}

ServerSync::SnapPull ServerSync::pull_snap_unlocked(SnapshotCursor& c, store::Record& out, Status& err) {
    auto cit = clients_.find(c.client_id);
    if (cit == clients_.end()) {
        err = Status::make(Code::Failed, "snapshot client missing");
        return SnapPull::Bad;
    }
    ClientSession& client = cit->second;
    auto after_cursor = [&](const std::string& kind, const std::string& key) {
        if (c.before_first) return true;
        if (kind != c.kind) return kind > c.kind;
        return key > c.key;
    };
    auto ingest = [&]() -> SnapPull {
        if (store_.history_floor_seq() > c.snap_seq) return SnapPull::Restart;
        const std::uint64_t mark = store_.seq();
        std::vector<store::WatchEvent> evs;
        if (!store_.poll_watches(c.hist_from, evs).is_ok()) return SnapPull::Restart;
        for (const auto& ev : evs) {
            if (ev.op != store::HistoryOp::Erase) continue;
            if (!visible_kind(ev.kind)) continue;
            if (!opts_.text_session.empty() && ev.key != opts_.text_session) continue;
            if (!after_cursor(ev.kind, ev.key)) continue;
            c.pending_erases.emplace(ev.kind, ev.key);
        }
        c.hist_from = evs.empty() ? std::max(c.hist_from, mark) : evs.back().tx_seq;
        return SnapPull::Got;
    };
    auto emit = [&](store::Record rec) -> SnapPull {
        if (rec.kind == kKindSessionTranscript &&
            !project_transcript(client.view, rec.value, !opts_.text_session.empty())) {
            err = Status::make(Code::Failed, "invalid stored transcript");
            return SnapPull::Bad;
        }
        out = std::move(rec);
        return SnapPull::Got;
    };

    constexpr int kBudget = 100000;
    for (int steps = 0; steps < kBudget; ++steps) {
        const SnapPull ing = ingest();
        if (ing == SnapPull::Restart) return SnapPull::Restart;
        if (ing == SnapPull::Bad) return SnapPull::Bad;

        store::Record live;
        const bool has_live = store_.next_record(c.kind, c.key, c.before_first, live);
        auto eit = c.before_first ? c.pending_erases.begin() : c.pending_erases.upper_bound({c.kind, c.key});
        bool has_erase = eit != c.pending_erases.end();
        if (!has_live && !has_erase) {
            const std::size_t nerase = c.pending_erases.size();
            const std::uint64_t hist = c.hist_from;
            const SnapPull again = ingest();
            if (again == SnapPull::Restart) return SnapPull::Restart;
            if (c.pending_erases.size() != nerase || c.hist_from != hist) continue;
            return SnapPull::End;
        }

        bool use_erase = false;
        if (has_erase && has_live) {
            const bool same = eit->first == live.kind && eit->second == live.key;
            const bool erase_less =
                eit->first < live.kind || (eit->first == live.kind && eit->second < live.key);
            if (same) {
                c.pending_erases.erase(eit);
                has_erase = false;
            } else if (erase_less) {
                use_erase = true;
            }
        } else if (has_erase) {
            use_erase = true;
        }

        if (use_erase) {
            const std::string kind = eit->first;
            const std::string key = eit->second;
            c.pending_erases.erase(eit);
            c.before_first = false;
            c.kind = kind;
            c.key = key;
            std::optional<store::Record> hist;
            if (!store_.get_at(kind, key, c.snap_seq, hist).is_ok()) return SnapPull::Restart;
            if (!hist) continue;
            return emit(std::move(*hist));
        }

        c.before_first = false;
        c.kind = live.kind;
        c.key = live.key;
        c.pending_erases.erase({live.kind, live.key});
        if (!visible_kind(live.kind)) continue;
        if (!opts_.text_session.empty() && live.key != opts_.text_session) continue;
        if (live.version > c.snap_seq) {
            std::optional<store::Record> hist;
            if (!store_.get_at(live.kind, live.key, c.snap_seq, hist).is_ok()) return SnapPull::Restart;
            if (!hist) continue;
            return emit(std::move(*hist));
        }
        return emit(std::move(live));
    }
    return SnapPull::Yield;
}

ServerSync::SnapBuild ServerSync::build_snap_stage_unlocked(Status& err) {
    err = Status::ok();
    if (!snapshot_.open) {
        err = Status::make(Code::Failed, "snapshot is not open");
        return SnapBuild::Failed;
    }
    if (snapshot_.phase != SnapshotCursor::Phase::End &&
        store_.history_floor_seq() > snapshot_.snap_seq) {
        return SnapBuild::Restart;
    }

    auto stage_end = [&](std::uint32_t total) {
        store::Writer we;
        we.u64(snapshot_.snap_seq);
        we.u32(total);
        SnapStage st;
        st.frame = wire::encode_frame(opts_.version, wire::MsgType::SnapshotEnd, we.out());
        st.after = snapshot_;
        st.after.phase = SnapshotCursor::Phase::End;
        st.after.total_recs = total;
        st.finishes = true;
        snap_stage_ = std::move(st);
    };

    if (snapshot_.phase == SnapshotCursor::Phase::End) {
        stage_end(snapshot_.total_recs);
        return SnapBuild::Staged;
    }

    if (snapshot_.phase == SnapshotCursor::Phase::Begin) {
        std::map<std::string, store::SchemaVersion> snap_kinds;
        for (const auto& [k, v] : store_.disk_kinds()) {
            if (!visible_kind(k)) continue;
            snap_kinds.emplace(k, v);
        }
        store::Writer wb;
        wb.u64(snapshot_.snap_seq);
        wb.u32(wire::kStreamedSnapshotChunks);
        wb.u32(static_cast<std::uint32_t>(snap_kinds.size()));
        for (const auto& [k, sv] : snap_kinds) {
            wb.str(k);
            write_schema(wb, sv);
        }
        SnapStage st;
        st.frame = wire::encode_frame(opts_.version, wire::MsgType::SnapshotBegin, wb.out());
        st.after = snapshot_;
        st.after.phase = SnapshotCursor::Phase::Chunks;
        st.finishes = false;
        snap_stage_ = std::move(st);
        return SnapBuild::Staged;
    }

    const std::size_t chunk_cap = opts_.max_chunk_bytes > 0 ? opts_.max_chunk_bytes : kDefaultChunkBytes;
    SnapshotCursor work = snapshot_;
    std::vector<store::Record> recs;
    std::size_t cur = 0;
    bool yielded = false;
    constexpr int kPulls = 100000;
    for (int pulls = 0; pulls < kPulls; ++pulls) {
        SnapshotCursor tentative = work;
        store::Record rec;
        const SnapPull p = pull_snap_unlocked(tentative, rec, err);
        if (p == SnapPull::Restart) return SnapBuild::Restart;
        if (p == SnapPull::Bad) {
            if (err.is_ok()) err = Status::make(Code::Failed, "snapshot scan failed");
            return SnapBuild::Failed;
        }
        if (p == SnapPull::End) break;
        if (p == SnapPull::Yield) {
            work = std::move(tentative);
            yielded = true;
            break;
        }
        const std::size_t approx = 32u + rec.kind.size() + rec.key.size() + rec.value.size();
        if (!recs.empty() && cur + approx > chunk_cap) break;
        work = tentative;
        cur += approx;
        ++work.total_recs;
        recs.push_back(std::move(rec));
        if (cur >= chunk_cap) break;
    }
    if (recs.empty()) {
        if (yielded) {
            snapshot_ = std::move(work);
            return SnapBuild::Progress;
        }
        stage_end(work.total_recs);
        return SnapBuild::Staged;
    }

    store::Writer wc;
    wc.u64(snapshot_.snap_seq);
    wc.u32(snapshot_.chunk_idx);
    wc.u32(static_cast<std::uint32_t>(recs.size()));
    for (const auto& rec : recs) {
        wc.str(rec.kind);
        wc.str(rec.key);
        wc.u64(rec.version);
        write_schema(wc, rec.schema);
        wc.bytes(rec.value);
    }
    SnapStage st;
    st.frame = wire::encode_frame(opts_.version, wire::MsgType::SnapshotChunk, wc.out());
    st.after = std::move(work);
    st.after.phase = SnapshotCursor::Phase::Chunks;
    st.after.chunk_idx = snapshot_.chunk_idx + 1;
    st.finishes = false;
    snap_stage_ = std::move(st);
    return SnapBuild::Staged;
}

Status ServerSync::stage_snapshot_unlocked() {
    if (snap_stage_ || !snapshot_.open) return Status::ok();
    int restarts = 0;
    for (int spins = 0; spins < 8; ++spins) {
        Status err = Status::ok();
        const SnapBuild built = build_snap_stage_unlocked(err);
        if (built == SnapBuild::Staged) return Status::ok();
        if (built == SnapBuild::Progress) continue;
        if (built == SnapBuild::Failed) return err;
        if (++restarts >= 4) return Status::make(Code::Failed, "snapshot history unavailable");
        restart_snapshot_unlocked();
    }
    return Status::ok();
}

Status ServerSync::send_delta_range(ClientSession& client, std::uint64_t after_seq) {
    if (after_seq != client.scanned_seq) client.last_transcript.reset();
    std::uint64_t head = store_.seq();
    if (after_seq > head) {
        return send_snapshot(client);
    }
    if (after_seq == head) {
        client.scanned_seq = head;
        return Status::ok();
    }

    std::vector<store::WatchEvent> events;
    if (!store_.poll_watches(after_seq, events).is_ok()) {
        return send_snapshot(client);
    }

    std::size_t i = 0;
    std::uint64_t prev_store_seq = after_seq;
    while (i < events.size()) {
        std::uint64_t tx = events[i].tx_seq;
        if (tx != prev_store_seq + 1) return send_snapshot(client);
        std::size_t j = i;
        while (j < events.size() && events[j].tx_seq == tx) ++j;

        std::uint32_t vis_count = 0;
        std::optional<std::size_t> remember;
        for (std::size_t k = i; k < j; ++k) {
            auto& ev = events[k];
            if (!visible_kind(ev.kind)) continue;
            if (!opts_.text_session.empty() && ev.key != opts_.text_session) {
                ev.kind.clear();
                continue;
            }
            if ((!opts_.text_session.empty() || client.view != TranscriptView::Full) && ev.kind == kKindSessionTranscript) {
                if (ev.op == store::HistoryOp::Put) {
                    if (!project_transcript(client.view, ev.value, !opts_.text_session.empty()))
                        return Status::make(Code::Failed, "invalid transcript update");
                    // A growing hidden reply would otherwise resend all visible history on every token.
                    const auto& prev = client.last_transcript;
                    if (prev && prev->first == ev.key && prev->second == ev.value) {
                        ev.kind.clear();
                        continue;
                    }
                    remember = k;
                } else {
                    client.last_transcript.reset();
                }
            }
            ++vis_count;
        }
        if (vis_count == 0 && client.client_epoch != 0) {
            // Transaction with no visible records: a wire-2 window is never sent one (its batches may
            // step over it). A wire-1 window (epoch 0) takes only contiguous batches, so it gets an
            // empty batch (count 0) instead, which keeps its sequence whole.
            client.scanned_seq = tx;
            prev_store_seq = tx;
            i = j;
            continue;
        }

        store::Writer w;
        w.u64(client.stream_seq);
        w.u64(tx);
        w.u32(vis_count);
        for (std::size_t k = i; k < j; ++k) {
            const auto& ev = events[k];
            if (ev.kind.empty() || !visible_kind(ev.kind)) continue;
            {
                std::lock_guard<std::mutex> kg(kinds_mu_);
                known_kinds_.insert(ev.kind);
            }
            w.u8(static_cast<std::uint8_t>(ev.op));
            w.str(ev.kind);
            w.str(ev.key);
            if (ev.op == store::HistoryOp::Put) {
                w.u64(ev.version);
                write_schema(w, ev.schema);
                w.bytes(ev.value);
            }
        }
        store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::DeltaBatch, w.out());
        Status s = send_frame_unlocked(kChannelState, std::move(frame));
        if (!s.is_ok()) return s;

        if (remember) {
            auto& ev = events[*remember];
            client.last_transcript.reset();
            if (ev.value.size() <= 2 * 1024 * 1024)
                client.last_transcript = std::make_shared<const TranscriptCache>(ev.key, std::move(ev.value));
        }
        client.stream_seq = tx;
        client.scanned_seq = tx;
        prev_store_seq = tx;
        ++deltas_sent_;
        i = j;
    }
    return Status::ok();
}

Status ServerSync::handle_hello(store::ByteSpan body) {
    store::Reader r(body);
    std::string client_id = r.str();
    std::uint64_t applied_seq = r.u64();
    std::uint64_t last_cmd_seq = r.u64();
    bool force_resync = r.u8() != 0;
    std::uint64_t client_epoch = 0;
    if (r.ok() && !r.done()) client_epoch = r.u64();
    const auto view = r.ok() && !r.done() ? static_cast<TranscriptView>(r.u8()) : TranscriptView::Full;
    if (view > TranscriptView::FoldPeers)
        return Status::make(Code::Refused, "unsupported transcript view");
    if (!r.ok() || !r.done() || client_id.empty()) return Status::make(Code::Refused, "malformed WindowHello");

    Status bs = check_and_bind_connection_unlocked(client_id);
    if (!bs.is_ok()) return bs;

    ClientSession& client = clients_[client_id];
    // The third field is the acked watermark only on a hello with an epoch (a wire-2 window,
    // WindowSync::send_hello_unlocked). A wire-1 window sends no epoch, and its third field is
    // next_cmd_seq, which counts commands sent whether or not they were acked: it is not trusted,
    // as wire 1 never trusted it, so a command lost on the way is still run when resent.
    const bool has_watermark = client_epoch != 0;
    const bool already_known = !enter_epoch_unlocked(
        client, client_id, client_epoch, has_watermark ? std::optional<std::uint64_t>(last_cmd_seq) : std::nullopt);

    std::uint64_t head = store_.seq();
    std::uint64_t floor = store_.history_floor_seq();
    std::vector<store::WatchEvent> probe_events;
    const bool history_truncated =
        (applied_seq < head) && !store_.poll_watches(applied_seq, probe_events).is_ok();
    const bool changed_view = client.view != view;
    client.view = view;
    client.last_transcript.reset();
    bool need_snap = changed_view || force_resync || applied_seq > head ||
                     (!already_known && applied_seq == 0 && head > 0) ||
                     history_truncated;

    // The head a resumed window can reach: transactions with no visible records are never
    // streamed, so when nothing visible follows applied_seq the window is already current.
    std::uint64_t visible_head = head;
    if (!need_snap && applied_seq < head && client.client_epoch != 0 &&
        std::all_of(probe_events.begin(), probe_events.end(),
                    [this](const store::WatchEvent& ev) {
                        return !visible_kind(ev.kind) ||
                               (!opts_.text_session.empty() && ev.key != opts_.text_session);
                    })) {
        visible_head = applied_seq;
    }
    store::Writer ws;
    ws.u8(need_snap ? 0 : 1);
    ws.u64(visible_head);
    ws.u64(floor);
    store::Bytes hello_frame = wire::encode_frame(opts_.version, wire::MsgType::ServerHello, ws.out());
    Status ss = send_frame_unlocked(kChannelState, std::move(hello_frame));
    if (!ss.is_ok()) return ss;

    Status rs;
    if (need_snap) {
        rs = send_snapshot(client);
    } else {
        client.stream_seq = applied_seq;
        client.scanned_seq = applied_seq;
        rs = send_delta_range(client, applied_seq);
    }
    if (!rs.is_ok()) return rs;
    // The hello counts as seen only once its reply is queued (sent, or in the outbox ahead of
    // anything newer on sync.state). Commands that reached this server before it and were ahead
    // of the record run now, in the order they came, judged against the watermark.
    if (client.client_epoch == 0 || has_watermark) client.hello_seen = true;
    if (client.hello_seen) stream_client_ = client_id;
    return replay_parked_unlocked(client);
}

// Run a session's held commands, oldest first, now that its hello is in. Each leaves the queue as
// it is judged; should one fail, the rest stay held and tick() replays them, so none is dropped.
Status ServerSync::replay_parked_unlocked(ClientSession& client) {
    while (client.hello_seen && !client.parked.empty()) {
        store::Bytes body = std::move(client.parked.front());
        client.parked.pop_front();
        client.parked_bytes -= std::min(client.parked_bytes, body.size());
        Status cs = handle_command(body);
        if (!cs.is_ok()) return cs;
    }
    return Status::ok();
}

// Every frame the server sends comes here. A frame the link refuses is kept and sent on a
// later tick, in order. Snapshot frames are made one at a time and admitted only up to
// max_outbox_bytes minus a reserve of a few chunks, so an ack, a blob chunk, or a SyncError
// still fits; past that limit the frame waits (Busy) and the link stays up. A snapshot larger
// than the cap is streamed. Any other frame that would pass the cap drops the link.
Status ServerSync::send_frame_unlocked(const std::string& ch, store::Bytes frame) {
    return send_frame_ref_unlocked(ch, frame, false);
}

Status ServerSync::send_frame_ref_unlocked(const std::string& ch, store::Bytes& frame, bool pause_if_full) {
    auto& q = outbox_[ch];
    const bool unlimited = opts_.max_outbox_bytes == 0;
    const std::size_t limit = pause_if_full ? snapshot_admit_limit_unlocked() : opts_.max_outbox_bytes;
    const bool fits = unlimited || outbox_bytes_ + frame.size() <= limit;
    if (q.empty()) {
        if (transport_.send(ch, frame.data(), frame.size()).is_ok()) {
            snap_progress_ = true;
            return Status::ok();
        }
        if (!pause_if_full || fits) ++sends_deferred_;
    }
    if (!fits) {
        if (pause_if_full) return Status::make(Code::Busy, "outbox full");
        return drop_link_unlocked(outbox_bytes_ + frame.size());
    }
    outbox_bytes_ += frame.size();
    q.push_back(std::move(frame));
    return Status::ok();
}

Status ServerSync::admit_snapshot_unlocked() {
    constexpr int kFramesPerCall = 256;
    for (int n = 0; n < kFramesPerCall && snapshot_.open; ++n) {
        Status ss = stage_snapshot_unlocked();
        if (!ss.is_ok()) return ss;
        if (!snap_stage_) return Status::ok();
        Status s = send_frame_ref_unlocked(kChannelState, snap_stage_->frame, true);
        if (s.code == Code::Busy) return Status::ok();
        if (!s.is_ok()) return s;
        const bool finishes = snap_stage_->finishes;
        snapshot_ = std::move(snap_stage_->after);
        snap_stage_.reset();
        if (finishes) {
            finish_snapshot_unlocked();
            return Status::ok();
        }
    }
    return Status::ok();
}

void ServerSync::finish_snapshot_unlocked() {
    auto it = clients_.find(snapshot_.client_id);
    if (it != clients_.end()) {
        it->second.stream_seq = snapshot_.snap_seq;
        it->second.scanned_seq = snapshot_.snap_seq;
    }
    snapshot_ = {};
    snap_stage_.reset();
    ++snapshots_sent_;
}

void ServerSync::flush_outbox_unlocked() {
    for (auto& [ch, q] : outbox_) {
        while (!q.empty()) {
            if (!transport_.send(ch, q.front().data(), q.front().size()).is_ok()) break;
            snap_progress_ = true;
            outbox_bytes_ -= std::min(outbox_bytes_, q.front().size());
            q.pop_front();
        }
    }
}

// The window has stopped reading: drop the link with the reason, and forget what was held for
// it and what was half read from it (the window resends its unanswered commands and says hello
// on the next link), and unbind its connection. Keep session dedup across reconnects.
Status ServerSync::drop_link_unlocked(std::size_t would_hold) {
    char why[200];
    std::snprintf(why, sizeof why,
                  "sync outbox would hold %zu bytes, past max_outbox_bytes=%zu: the window is not reading; "
                  "dropping the link",
                  would_hold, opts_.max_outbox_bytes);
    return drop_link_why_unlocked(why);
}

Status ServerSync::drop_link_why_unlocked(const std::string& why) {
    clear_link_buffers_unlocked();
    const std::uint64_t conn_id = current_link_unlocked();
    if (auto it = conn_to_client_.find(conn_id); it != conn_to_client_.end()) {
        if (auto lit = live_client_to_conn_.find(it->second);
            lit != live_client_to_conn_.end() && lit->second == conn_id) {
            live_client_to_conn_.erase(lit);
        }
        conn_to_client_.erase(it);
    }
    ++links_dropped_;
    std::fprintf(stderr, "nexus sync: %s\n", why.c_str());
    transport_.drop_link(why);
    return Status::make(Code::Closed, why);
}

// No injected clock. A snapshot still open, or bytes still held, with nothing accepted by the
// transport for snapshot_stall_ticks tick() calls, drops the link. Queueing is not progress.
Status ServerSync::note_stall_unlocked() {
    const bool owed = snapshot_.open || outbox_bytes_ > 0;
    if (!owed || snap_progress_) stall_ticks_ = 0;
    else if (stall_ticks_ < 0xffffffffu) ++stall_ticks_;
    snap_progress_ = false;
    if (owed && opts_.snapshot_stall_ticks > 0 && stall_ticks_ >= opts_.snapshot_stall_ticks) {
        char why[240];
        std::snprintf(why, sizeof why,
                      "sync stalled for %u ticks: the window is not reading; dropping the link",
                      static_cast<unsigned>(stall_ticks_));
        return drop_link_why_unlocked(why);
    }
    return Status::ok();
}

bool ServerSync::outbox_holds_unlocked(const std::string& ch) const {
    auto it = outbox_.find(ch);
    return it != outbox_.end() && !it->second.empty();
}

Status ServerSync::handle_watermark(store::ByteSpan body) {
    store::Reader r(body);
    std::string client_id = r.str();
    std::uint64_t client_epoch = r.u64();
    std::uint64_t watermark = r.u64();
    if (!r.ok() || !r.done() || client_id.empty()) return Status::make(Code::Refused, "malformed CommandWatermark");
    Status bs = check_and_bind_connection_unlocked(client_id);
    if (!bs.is_ok()) return bs;
    auto it = clients_.find(client_id);
    // Only for the epoch this server has a session on; a stale epoch's mark waits for its hello.
    if (client_epoch == 0 || it == clients_.end() || !it->second.initialized || it->second.client_epoch != client_epoch) {
        return Status::ok();
    }
    apply_watermark_unlocked(it->second, watermark);
    return Status::ok();
}

Status ServerSync::handle_resync(store::ByteSpan body) {
    store::Reader r(body);
    std::string client_id = r.str();
    std::uint64_t applied_seq = r.u64();
    if (!r.ok() || !r.done() || client_id.empty()) return Status::make(Code::Refused, "malformed ResyncRequest");
    Status bs = check_and_bind_connection_unlocked(client_id);
    if (!bs.is_ok()) return bs;
    // Resync has no view field. Wait for the link's hello before sending history.
    if (stream_client_ != client_id) return Status::ok();
    ClientSession& client = clients_[client_id];
    client.client_id = client_id;
    client.initialized = true;
    client.stream_seq = applied_seq;
    client.scanned_seq = applied_seq;
    return send_delta_range(client, applied_seq);
}

Status ServerSync::handle_command(store::ByteSpan body, bool* stalled) {
    store::Reader r(body);
    SyncCommand cmd;
    cmd.client_id = r.str();
    cmd.cmd_seq = r.u64();
    cmd.name = r.str();
    cmd.payload = r.bytes();
    std::uint64_t client_epoch = 0;
    if (r.ok() && !r.done()) client_epoch = r.u64();
    if (!r.ok() || !r.done() || cmd.client_id.empty() || cmd.cmd_seq == 0) {
        return Status::make(Code::Refused, "malformed SyncCommand");
    }

    Status bs = check_and_bind_connection_unlocked(cmd.client_id);
    if (!bs.is_ok()) return bs;

    ClientSession& client = clients_[cmd.client_id];
    (void)enter_epoch_unlocked(client, cmd.client_id, client_epoch, std::nullopt);
    cmd.client_epoch = client.client_epoch;
    CommandResult res;
    res.cmd_seq = cmd.cmd_seq;

    if (is_dedup_corrupt_unlocked(cmd.client_id, client.client_epoch)) {
        const std::string why = "corrupt durable dedup record for " + dedup_store_key(cmd.client_id, client.client_epoch);
        emit_sync_error(Code::Refused, why);
        res.accepted = false;
        res.code = static_cast<std::uint32_t>(Code::Refused);
        res.payload.assign(why.begin(), why.end());
    } else if (cmd.cmd_seq <= client.last_cmd_seq) {
        ++deduped_cmds_;
        observe(SyncStep::DedupCmd, store_.seq(), cmd.cmd_seq, 1);
        auto it = std::find_if(client.recent_acks.begin(), client.recent_acks.end(),
                               [&](const CommandResult& a) { return a.cmd_seq == cmd.cmd_seq; });
        if (it != client.recent_acks.end()) {
            res = *it;
        } else {
            auto sp = std::find_if(client.spillover_acks.begin(), client.spillover_acks.end(),
                                   [&](const CommandResult& a) { return a.cmd_seq == cmd.cmd_seq; });
            if (sp != client.spillover_acks.end()) {
                res = *sp;
            } else {
                res.accepted = false;
                res.code = static_cast<std::uint32_t>(Code::AckEvicted);
                const std::string why = "ack_evicted";
                res.payload.assign(why.begin(), why.end());
            }
        }
    } else if (cmd.cmd_seq > client.last_cmd_seq + 1 && !client.hello_seen && client.client_epoch != 0) {
        // The epoch was entered by a command, before its hello (sync.state and sync.cmd are not
        // ordered against each other). The record may lag the window's watermark, so this is not
        // known to be out of order: hold it unanswered and judge it once the hello's watermark is
        // in (handle_hello). Past the bound (count or bytes) it is not taken at all: the caller
        // stops reading sync.cmd here, and this command and all behind it wait in the transport
        // until the hello lets them be judged in order. Nothing is dropped or answered early, and
        // the window, whose hello is already on its way, has nothing to resend. (A wire-1 window
        // has no watermark, so its commands are judged at once, as wire 1 did.)
        const std::size_t sz = body.size();
        const bool room = client.parked.size() < opts_.max_parked_cmds_per_client &&
                          (client.parked.empty() || client.parked_bytes + sz <= opts_.max_parked_bytes_per_client);
        if (!room && stalled != nullptr) {
            *stalled = true;
            return Status::ok();
        }
        client.parked.emplace_back(body.begin(), body.end());
        client.parked_bytes += sz;
        return Status::ok();
    } else if (cmd.cmd_seq > client.last_cmd_seq + 1) {
        res.accepted = false;
        res.code = static_cast<std::uint32_t>(Code::OutOfOrder);
    } else {
        auto append_ack = [&](ClientSession& cs, const CommandResult& r_in) {
            cs.last_cmd_seq = cmd.cmd_seq;
            cs.recent_acks.push_back(r_in);
            while (cs.recent_acks.size() > opts_.max_cmd_history_per_client) {
                CommandResult evicted = std::move(cs.recent_acks.front());
                cs.recent_acks.pop_front();
                if (opts_.max_spillover_acks_per_client > 0) {
                    cs.spillover_acks.push_back(std::move(evicted));
                    while (cs.spillover_acks.size() > opts_.max_spillover_acks_per_client) {
                        cs.spillover_acks.pop_front();
                    }
                }
            }
        };
        // Single atomic transaction: command effect + per-(client_id, client_epoch) durable dedup record.
        ClientSession next_cs = client;
        std::vector<std::pair<std::string, std::uint64_t>> dropped;
        store::Status tx_st = store_.transact([&](store::Transaction& tx) -> store::Status {
            res = CommandResult{};
            res.cmd_seq = cmd.cmd_seq;
            if (cmd_handler_) {
                store::Status hst = cmd_handler_(cmd, tx, res);
                res.cmd_seq = cmd.cmd_seq;
                if (!hst.is_ok()) return hst;
            } else {
                res.accepted = false;
                res.code = static_cast<std::uint32_t>(Code::Refused);
            }
            next_cs = client;
            append_ack(next_cs, res);
            return write_dedup_unlocked(tx, next_cs, dropped);
        });
        if (tx_st.is_ok()) {
            client = std::move(next_cs);
            commit_dedup_unlocked(client, dropped);
            ++executed_cmds_;
            observe(SyncStep::ExecCmd, store_.seq(), cmd.cmd_seq, 1);
        } else {
            // The handler's writes are rolled back, but the seq is consumed with a definite Failed
            // outcome. The window drops a command once it has an ack, so keeping the seq open
            // would refuse every later command OutOfOrder. Retrying is the caller's choice: it
            // sends a new command. The Failed ack is recorded durably so a resend after a lost
            // ack, even across a restart, gets this same answer and never runs the command.
            res.accepted = false;
            res.code = static_cast<std::uint32_t>(Code::Failed);
            if (res.payload.empty() && !tx_st.message().empty()) {
                const auto& msg = tx_st.message();
                res.payload.assign(msg.begin(), msg.end());
            }
            next_cs = client;
            append_ack(next_cs, res);
            store::Status rec_st = next_cs.client_epoch == 0 ? store::Status::ok()
                                   : store_.transact([&](store::Transaction& tx) -> store::Status {
                return write_dedup_unlocked(tx, next_cs, dropped);
            });
            client = std::move(next_cs);
            // If even the record cannot be written, the seq is consumed in memory only. After a
            // restart the durable record lags by this seq, and the window's hello watermark
            // (which counts this acked seq) lifts the server past it: see enter_epoch_unlocked.
            if (rec_st.is_ok()) commit_dedup_unlocked(client, dropped);
        }
    }

    store::Writer wa;
    wa.str(cmd.client_id);
    wa.u64(res.cmd_seq);
    wa.u8(res.accepted ? 1 : 0);
    wa.u32(res.code);
    wa.bytes(res.payload);
    if (client.client_epoch != 0) wa.u64(client.client_epoch);
    store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::CommandAck, wa.out());
    return send_frame_unlocked(kChannelCmd, std::move(frame));
}

Status ServerSync::send_blob_payload(const std::string& blob_id, const store::Bytes& data) {
    std::uint32_t crc = store::crc32c(data);
    std::size_t cap = opts_.max_chunk_bytes > 0 ? opts_.max_chunk_bytes : kDefaultChunkBytes;
    std::size_t off = 0;
    do {
        std::size_t len = data.empty() ? 0 : std::min(cap, data.size() - off);
        store::Writer wb;
        wb.str(blob_id);
        wb.u64(static_cast<std::uint64_t>(data.size()));
        wb.u32(crc);
        wb.u64(static_cast<std::uint64_t>(off));
        wb.bytes(store::ByteSpan(data.data() + off, len));
        store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::BlobChunk, wb.out());
        Status s = send_frame_unlocked(kChannelBlob, std::move(frame));
        if (!s.is_ok()) return s;
        off += len;
    } while (off < data.size());
    observe(SyncStep::SyncBlob, store_.seq(), 0, data.size());
    return Status::ok();
}

Status ServerSync::handle_blob_request(store::ByteSpan body) {
    store::Reader r(body);
    std::string blob_id = r.str();
    if (!r.ok() || !r.done() || blob_id.empty()) return Status::make(Code::Refused, "malformed BlobRequest");
    auto it = blobs_.find(blob_id);
    if (it == blobs_.end()) {
        emit_sync_error(Code::NotFound, "blob not found: " + blob_id);
        return Status::ok();
    }
    return send_blob_payload(blob_id, it->second);
}

Status ServerSync::pump_channel(const std::string& ch) {
    std::uint8_t scratch[kRxScratchBytes];
    auto& fb = rx_frames_[ch].buf;
    const bool is_cmd = ch == kChannelCmd;
    // While acks wait in the outbox, read no more commands: their acks would only pile up. Nor,
    // while sync.state frames wait or a snapshot is still being admitted, any hello or resync
    // request: each would queue another snapshot behind the one the window has not read.
    if (is_cmd && outbox_holds_unlocked(kChannelCmd)) return Status::ok();
    if (ch == kChannelState && (snapshot_.open || outbox_holds_unlocked(kChannelState))) return Status::ok();
    if (is_cmd && stalled_cmd_.has_value()) {
        // sync.cmd stopped at a command its client could not hold; try it again (its hello may be in).
        store::Bytes body = std::move(*stalled_cmd_);
        stalled_cmd_.reset();
        bool still = false;
        Status hs = handle_command(body, &still);
        if (still) {
            stalled_cmd_ = std::move(body);
            return Status::ok();
        }
        if (!hs.is_ok()) return hs;
    }
    for (int iter = 0; iter < 64; ++iter) {
        // Frames left unread behind a stall stay in fb; never read past one frame's worth.
        if (fb.size() + sizeof(scratch) > kMaxFrameBytes + 64u) break;
        std::size_t got = 0;
        Status rs = transport_.receive(ch, scratch, sizeof(scratch), got);
        if (!rs.is_ok()) return rs;
        if (got == 0) break;
        fb.insert(fb.end(), scratch, scratch + got);
        if (fb.size() > kMaxFrameBytes + 64u) {
            fb.clear();
            return Status::make(Code::Failed, "rx frame buffer exceeded limit");
        }
    }

    for (;;) {
        // A hello just read may have queued a snapshot: the rest of sync.state waits behind it.
        if (ch == kChannelState && (snapshot_.open || outbox_holds_unlocked(kChannelState))) break;
        wire::FrameHeader hdr;
        store::Bytes body;
        bool got_frame = false;
        Status ps = wire::pop_frame(fb, hdr, body, got_frame);
        if (!ps.is_ok()) return ps;
        if (!got_frame) break;
        if (!SyncVersion::compatible(opts_.version, hdr.version)) {
            observe(SyncStep::VersionRefused, store_.seq(), 0, 1);
            const std::string why = version_refusal(opts_.version, hdr.version, true);
            emit_sync_error(Code::VersionMismatch, why);
            return Status::make(Code::VersionMismatch, why);
        }
        Status hs;
        switch (hdr.type) {
            case wire::MsgType::WindowHello: hs = handle_hello(body); break;
            case wire::MsgType::Command: {
                bool stall = false;
                hs = handle_command(body, &stall);
                if (stall) {
                    stalled_cmd_ = std::move(body);
                    ++cmd_read_stalls_;
                    return Status::ok();
                }
                break;
            }
            case wire::MsgType::ResyncRequest: hs = handle_resync(body); break;
            case wire::MsgType::BlobRequest: hs = handle_blob_request(body); break;
            case wire::MsgType::CommandWatermark: hs = handle_watermark(body); break;
            case wire::MsgType::ServerHello:
            case wire::MsgType::SnapshotBegin:
            case wire::MsgType::SnapshotChunk:
            case wire::MsgType::SnapshotEnd:
            case wire::MsgType::DeltaBatch:
            case wire::MsgType::CommandAck:
            case wire::MsgType::BlobChunk:
            case wire::MsgType::SyncError:
                hs = Status::make(Code::Refused, "unexpected client message type");
                break;
        }
        if (!hs.is_ok()) return hs;
    }
    return Status::ok();
}

void ServerSync::clear_link_buffers_unlocked() {
    stream_client_.clear();
    // A dropped link may still have references to these queues on the call stack.
    for (auto& [ch, q] : outbox_) q.clear();
    outbox_bytes_ = 0;
    for (auto& [ch, fb] : rx_frames_) fb.buf.clear();
    // The window resends unanswered commands. Never judge an old link's held
    // commands against a later hello, even for the same client and epoch.
    for (auto& [id, client] : clients_) {
        client.hello_seen = false;
        client.last_transcript.reset();
        client.parked.clear();
        client.parked_bytes = 0;
    }
    stalled_cmd_.reset();
    buffered_conn_id_ = 0;
    snapshot_ = {};
    snap_stage_.reset();
    stall_ticks_ = 0;
    snap_progress_ = false;
}

Status ServerSync::tick() {
    std::lock_guard<std::mutex> g(mu_);
    // The transport serves one link. Don't flush an old link's frames to its successor.
    const auto current_link = current_link_unlocked();
    if (buffered_conn_id_ && buffered_conn_id_ != current_link) clear_link_buffers_unlocked();
    buffered_conn_id_ = current_link;
    flush_outbox_unlocked();
    Status s = admit_snapshot_unlocked();
    if (!s.is_ok()) return s;
    s = pump_channel(kChannelState);
    if (!s.is_ok()) return s;
    if (auto it = clients_.find(stream_client_); it != clients_.end()) {
        s = replay_parked_unlocked(it->second);
        if (!s.is_ok()) return s;
    }
    s = pump_channel(kChannelCmd);
    if (!s.is_ok()) return s;
    s = pump_channel(kChannelBlob);
    if (!s.is_ok()) return s;

    // No new catch-up while a snapshot is still going out, or sync.state frames wait.
    if (!snapshot_.open && !outbox_holds_unlocked(kChannelState)) {
        // A command can establish a session before its hello supplies a view.
        // Retained sessions for disconnected windows have no stream on this link.
        auto it = clients_.find(stream_client_);
        if (it != clients_.end() && it->second.hello_seen && it->second.scanned_seq < store_.seq()) {
            Status ds = send_delta_range(it->second, it->second.scanned_seq);
            if (!ds.is_ok()) return ds;
        }
    }
    flush_outbox_unlocked();
    s = admit_snapshot_unlocked();
    if (!s.is_ok()) return s;
    flush_outbox_unlocked();
    return note_stall_unlocked();
}

Status ServerSync::save_handover(store::Bytes& out) const {
    std::lock_guard<std::mutex> g(mu_);
    store::Writer w;
    w.u32(wire::kHandoverMagic);
    // Choice: while a lazy cursor is open, min_reader_major is kServerHandoverCursorReader
    // (3), not a wire-major bump. An older server then refuses the blob in
    // SyncVersion::compatible (VersionMismatch) instead of reading a tail it does not
    // know and failing "corrupt server handover". A handover with no open cursor keeps
    // opts_.version, so an older reader still accepts it. The tail is the cursor (tag 2),
    // not encoded frames: the one staged frame lives only in memory and is rebuilt after
    // restore. Tag 1 (a frame pile) is not this layout.
    SyncVersion hv = opts_.version;
    if (snapshot_.open) hv.min_reader_major = kServerHandoverCursorReader;
    wire::write_version(w, hv);
    w.u32(static_cast<std::uint32_t>(clients_.size()));
    for (const auto& [id, cs] : clients_) {
        w.str(id);
        w.u64(cs.stream_seq);
        w.u64(cs.last_cmd_seq);
        w.u32(static_cast<std::uint32_t>(cs.spillover_acks.size() + cs.recent_acks.size()));
        for (const auto& ack : cs.spillover_acks) {
            w.u64(ack.cmd_seq);
            w.u8(ack.accepted ? 1 : 0);
            w.u32(ack.code);
            w.bytes(ack.payload);
        }
        for (const auto& ack : cs.recent_acks) {
            w.u64(ack.cmd_seq);
            w.u8(ack.accepted ? 1 : 0);
            w.u32(ack.code);
            w.bytes(ack.payload);
        }
    }
    w.u32(static_cast<std::uint32_t>(blobs_.size()));
    for (const auto& [bid, bd] : blobs_) {
        w.str(bid);
        w.bytes(bd);
    }
    w.u32(static_cast<std::uint32_t>(clients_.size()));
    for (const auto& [id, cs] : clients_) {
        w.str(id);
        w.u64(cs.client_epoch);
    }
    // Commands read but not yet judged go with the session, so a swap never drops one: each
    // client's held commands and whether its hello is in, the command sync.cmd stopped at, and the
    // bytes read from each channel and not yet taken as frames.
    w.u32(static_cast<std::uint32_t>(clients_.size()));
    for (const auto& [id, cs] : clients_) {
        w.str(id);
        w.u8(static_cast<std::uint8_t>((cs.hello_seen ? 1 : 0) | (static_cast<unsigned>(cs.view) << 1)));
        w.u32(static_cast<std::uint32_t>(cs.parked.size()));
        for (const auto& b : cs.parked) w.bytes(b);
    }
    w.u8(stalled_cmd_.has_value() ? 1 : 0);
    if (stalled_cmd_.has_value()) w.bytes(*stalled_cmd_);
    w.u32(static_cast<std::uint32_t>(rx_frames_.size()));
    for (const auto& [ch, fb] : rx_frames_) {
        w.str(ch);
        w.bytes(fb.buf);
    }
    w.u32(static_cast<std::uint32_t>(outbox_.size()));  // frames the link refused, still to send
    for (const auto& [ch, q] : outbox_) {
        w.str(ch);
        w.u32(static_cast<std::uint32_t>(q.size()));
        for (const auto& f : q) w.bytes(f);
    }
    // Optional server-only tail. The binding owns all buffered bytes, even
    // when a command has arrived ahead of the hello that selects the view.
    w.u64(buffered_conn_id_);
    const auto bound = conn_to_client_.find(buffered_conn_id_);
    w.str(bound == conn_to_client_.end() ? std::string{} : bound->second);
    // Cursor only. Older handovers end at the binding, which this reader still accepts.
    if (snapshot_.open) {
        w.u8(static_cast<std::uint8_t>(2));
        w.str(snapshot_.client_id);
        w.u64(snapshot_.snap_seq);
        w.u8(static_cast<std::uint8_t>(snapshot_.phase));
        w.u8(static_cast<std::uint8_t>(snapshot_.before_first ? 1 : 0));
        w.str(snapshot_.kind);
        w.str(snapshot_.key);
        w.u32(snapshot_.chunk_idx);
        w.u32(snapshot_.total_recs);
        w.u64(snapshot_.hist_from);
        w.u32(static_cast<std::uint32_t>(snapshot_.pending_erases.size()));
        for (const auto& ek : snapshot_.pending_erases) {
            w.str(ek.first);
            w.str(ek.second);
        }
    }
    w.u32(store::crc32c(w.out()));
    out = w.take();
    return Status::ok();
}

Status ServerSync::restore_handover(store::ByteSpan data) {
    if (data.size() < 8) return Status::make(Code::Refused, "server handover too short");
    std::size_t body_len = data.size() - 4;
    if (store::crc32c(data.subspan(0, body_len)) != store::get_u32(data.data() + body_len)) {
        return Status::make(Code::Failed, "server handover CRC mismatch");
    }
    store::Reader r(data.subspan(0, body_len));
    if (r.u32() != wire::kHandoverMagic) return Status::make(Code::Refused, "bad server handover magic");
    SyncVersion ver;
    if (!wire::read_version(r, ver)) return Status::make(Code::Failed, "bad server handover version");
    if (!server_handover_readable(opts_.version, ver)) {
        observe(SyncStep::VersionRefused, store_.seq(), 0, 1);
        return Status::make(Code::VersionMismatch, version_refusal(opts_.version, ver, true));
    }

    std::map<std::string, ClientSession> restored_clients;
    std::uint32_t cc = r.u32();
    for (std::uint32_t i = 0; i < cc && r.ok(); ++i) {
        ClientSession cs;
        cs.client_id = r.str();
        cs.initialized = true;
        cs.hello_seen = true;  // a live session handed over: its window's state is exact here
        cs.stream_seq = r.u64();
        cs.scanned_seq = cs.stream_seq;
        cs.last_cmd_seq = r.u64();
        std::uint32_t ac = r.u32();
        for (std::uint32_t j = 0; j < ac && r.ok(); ++j) {
            CommandResult res;
            res.cmd_seq = r.u64();
            res.accepted = r.u8() != 0;
            res.code = r.u32();
            res.payload = r.bytes();
            cs.recent_acks.push_back(std::move(res));
            while (cs.recent_acks.size() > opts_.max_cmd_history_per_client) {
                CommandResult ev = std::move(cs.recent_acks.front());
                cs.recent_acks.pop_front();
                if (opts_.max_spillover_acks_per_client > 0) {
                    cs.spillover_acks.push_back(std::move(ev));
                    while (cs.spillover_acks.size() > opts_.max_spillover_acks_per_client) {
                        cs.spillover_acks.pop_front();
                    }
                }
            }
        }
        restored_clients.emplace(cs.client_id, std::move(cs));
    }

    std::map<std::string, store::Bytes> restored_blobs;
    std::uint32_t bc = r.u32();
    for (std::uint32_t i = 0; i < bc && r.ok(); ++i) {
        std::string bid = r.str();
        store::Bytes bd = r.bytes();
        restored_blobs.emplace(std::move(bid), std::move(bd));
    }
    if (r.ok() && !r.done()) {
        std::uint32_t ec = r.u32();
        for (std::uint32_t i = 0; i < ec && r.ok(); ++i) {
            std::string id = r.str();
            std::uint64_t ep = r.u64();
            auto it = restored_clients.find(id);
            if (it != restored_clients.end()) it->second.client_epoch = ep;
        }
    }
    std::optional<store::Bytes> restored_stalled;
    std::map<std::string, FrameBuf> restored_rx;
    if (r.ok() && !r.done()) {
        std::uint32_t hc = r.u32();
        for (std::uint32_t i = 0; i < hc && r.ok(); ++i) {
            std::string id = r.str();
            const auto flags = r.u8();
            const bool seen = (flags & 1) != 0;
            const auto view = static_cast<TranscriptView>(flags >> 1);
            if (view > TranscriptView::FoldPeers) return Status::make(Code::Failed, "bad transcript view");
            std::uint32_t pc = r.u32();
            std::deque<store::Bytes> parked;
            std::size_t parked_bytes = 0;
            for (std::uint32_t j = 0; j < pc && r.ok(); ++j) {
                parked.push_back(r.bytes());
                parked_bytes += parked.back().size();
            }
            auto it = restored_clients.find(id);
            if (it != restored_clients.end()) {
                it->second.hello_seen = seen;
                it->second.view = view;
                it->second.parked = std::move(parked);
                it->second.parked_bytes = parked_bytes;
            }
        }
        if (r.u8() != 0) restored_stalled = r.bytes();
        std::uint32_t rc = r.u32();
        for (std::uint32_t i = 0; i < rc && r.ok(); ++i) {
            std::string ch = r.str();
            store::Bytes b = r.bytes();
            restored_rx[ch].buf.assign(b.begin(), b.end());
        }
    }
    std::map<std::string, std::deque<store::Bytes>> restored_outbox;
    if (r.ok() && !r.done()) {
        std::uint32_t oc = r.u32();
        for (std::uint32_t i = 0; i < oc && r.ok(); ++i) {
            std::string ch = r.str();
            std::uint32_t n = r.u32();
            auto& q = restored_outbox[ch];
            for (std::uint32_t j = 0; j < n && r.ok(); ++j) q.push_back(r.bytes());
        }
    }
    std::uint64_t saved_link = 0;
    std::string bound;
    const bool has_link = r.ok() && !r.done();
    SnapshotCursor restored_snap;
    if (has_link) {
        saved_link = r.u64();
        bound = r.str();
        if (r.ok() && !r.done()) {
            if (r.u8() != 2) return Status::make(Code::Failed, "corrupt server handover");
            restored_snap.open = true;
            restored_snap.client_id = r.str();
            restored_snap.snap_seq = r.u64();
            const auto phase = r.u8();
            if (phase > static_cast<std::uint8_t>(SnapshotCursor::Phase::End))
                return Status::make(Code::Failed, "corrupt server handover");
            restored_snap.phase = static_cast<SnapshotCursor::Phase>(phase);
            restored_snap.before_first = r.u8() != 0;
            restored_snap.kind = r.str();
            restored_snap.key = r.str();
            restored_snap.chunk_idx = r.u32();
            restored_snap.total_recs = r.u32();
            restored_snap.hist_from = r.u64();
            const std::uint32_t ne = r.u32();
            for (std::uint32_t i = 0; i < ne && r.ok(); ++i) {
                std::string kind = r.str();
                std::string key = r.str();
                restored_snap.pending_erases.emplace(std::move(kind), std::move(key));
            }
        }
    } else if (restored_clients.size() == 1) {
        // Older handovers had no binding. Only a single session is unambiguous.
        bound = restored_clients.begin()->first;
    }
    if (!r.ok() || !r.done()) return Status::make(Code::Failed, "corrupt server handover");

    std::lock_guard<std::mutex> g(mu_);
    clients_ = std::move(restored_clients);
    blobs_ = std::move(restored_blobs);
    stream_client_.clear();
    if (!active_conn_id_ && !transport_.connection_id()) active_conn_id_ = saved_link;
    const auto current = current_link_unlocked();
    const auto existing = conn_to_client_.find(current);
    const auto owner = live_client_to_conn_.find(bound);
    if ((has_link && saved_link != current) || (!has_link && clients_.size() > 1) ||
        (existing != conn_to_client_.end() && existing->second != bound) ||
        (owner != live_client_to_conn_.end() && owner->second != current)) {
        // Different link or ambiguous legacy handover: retain dedup, wait
        // for a new hello, and never flush another window's queued frames.
        clear_link_buffers_unlocked();
        return Status::ok();
    }
    if (!bound.empty()) {
        conn_to_client_[current] = bound;
        live_client_to_conn_[bound] = current;
        if (const auto it = clients_.find(bound); it != clients_.end() && it->second.hello_seen)
            stream_client_ = bound;
    }
    buffered_conn_id_ = current;
    stalled_cmd_ = std::move(restored_stalled);
    rx_frames_ = std::move(restored_rx);
    outbox_ = std::move(restored_outbox);
    outbox_bytes_ = 0;
    for (const auto& [ch, q] : outbox_) {
        for (const auto& f : q) outbox_bytes_ += f.size();
    }
    snapshot_ = std::move(restored_snap);
    snap_stage_.reset();
    stall_ticks_ = 0;
    snap_progress_ = false;
    return Status::ok();
}

bool ServerSync::has_client(const std::string& id) const { std::lock_guard<std::mutex> g(mu_); return clients_.count(id) > 0; }
std::uint64_t ServerSync::client_stream_seq(const std::string& id) const {
    std::lock_guard<std::mutex> g(mu_);
    auto it = clients_.find(id);
    return it == clients_.end() ? 0 : it->second.stream_seq;
}
std::uint64_t ServerSync::client_last_cmd_seq(const std::string& id) const {
    std::lock_guard<std::mutex> g(mu_);
    auto it = clients_.find(id);
    return it == clients_.end() ? 0 : it->second.last_cmd_seq;
}
std::size_t ServerSync::durable_dedup_records() const { std::lock_guard<std::mutex> g(mu_); return durable_dedup_.size(); }
std::uint64_t ServerSync::dedup_cap_overflows() const { std::lock_guard<std::mutex> g(mu_); return dedup_cap_overflows_; }
std::uint64_t ServerSync::cmd_read_stalls() const { std::lock_guard<std::mutex> g(mu_); return cmd_read_stalls_; }
std::uint64_t ServerSync::sends_deferred() const { std::lock_guard<std::mutex> g(mu_); return sends_deferred_; }
std::size_t ServerSync::outbox_bytes() const { std::lock_guard<std::mutex> g(mu_); return outbox_bytes_; }
std::size_t ServerSync::outbox_frames() const {
    std::lock_guard<std::mutex> g(mu_);
    std::size_t n = 0;
    for (const auto& [ch, q] : outbox_) n += q.size();
    return n;
}
std::uint64_t ServerSync::links_dropped() const { std::lock_guard<std::mutex> g(mu_); return links_dropped_; }
std::uint64_t ServerSync::executed_cmds() const { std::lock_guard<std::mutex> g(mu_); return executed_cmds_; }
std::uint64_t ServerSync::deduped_cmds() const { std::lock_guard<std::mutex> g(mu_); return deduped_cmds_; }
std::uint64_t ServerSync::snapshots_sent() const { std::lock_guard<std::mutex> g(mu_); return snapshots_sent_; }
std::uint64_t ServerSync::deltas_sent() const { std::lock_guard<std::mutex> g(mu_); return deltas_sent_; }

}  // namespace nexus::app::sync
