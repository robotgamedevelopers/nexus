#include "wire.h"
#include "../common/peer_question.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <optional>

namespace nexus::app::sync {
namespace {

constexpr std::size_t kRxScratchBytes = 64u * 1024u;

bool is_internal_sync_kind(std::string_view kind) noexcept {
    return kind == kSyncDedupKind || kind == kKindPromptOutbox;
}

}  // namespace

// Project a copy at the sync boundary. Never send the source row on a decode failure.
bool wire::project_transcript(TranscriptView view, store::Bytes& value, bool text_only) {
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
        // Never infer visibility from text. A command answer or someone's prose
        // can legitimately contain the same strings as a hidden tool or bus row.
        if (e.tool) continue;
        if (e.peer) {
            if (e.kind != SyncedTranscriptKind::Ai) continue; // bus envelope or peer notice
            if (view == TranscriptView::FoldPeers) {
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

namespace {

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

void write_schema(store::Writer& w, const store::SchemaVersion& sv) {
    w.u16(sv.major);
    w.u16(sv.minor);
    w.u16(sv.min_reader_major);
}

}  // namespace

ServerSync::ServerSync(store::Store& store, ChannelTransport& transport, ServerOptions opts)
    : store_(store), transport_(transport), opts_(std::move(opts)) {}

ServerSync::~ServerSync() { stop(); }

Status ServerSync::set_ui_bundle(UiBundleRef bundle) {
    if (bundle && (bundle->bytes.size() > kMaxFrameBytes - 19u ||
                   bundle->stamp != ui_bundle_stamp(bundle->bytes)))
        return Status::make(Code::Refused, "invalid UI bundle size or stamp");
    std::lock_guard<std::mutex> g(mu_);
    ui_bundle_ = std::move(bundle);
    if (!ui_bundle_ || ui_bundle_->stamp.empty()) ui_sent_stamp_.clear();
    return Status::ok();
}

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

void ServerSync::clear_projection_cache() {
    projected_.clear();
    projected_bytes_ = 0;
}

void ServerSync::remember_projection(const std::string& key, store::Bytes value) {
    constexpr std::size_t limit = 2u * 1024u * 1024u;
    auto it = projected_.find(key);
    if (it != projected_.end()) {
        projected_bytes_ -= it->first.size() + it->second.size();
        projected_.erase(it);
    }
    const auto size = key.size() + value.size();
    if (value.empty() || size > limit) return;
    if (projected_bytes_ + size > limit || projected_.size() >= 1024) clear_projection_cache();
    projected_bytes_ += size;
    projected_.emplace(key, std::move(value));
}

Status ServerSync::send_snapshot(ClientSession& client) {
    clear_projection_cache();
    std::uint64_t snap_seq = 0;
    std::map<std::string, store::SchemaVersion> snap_kinds;
    std::vector<store::Record> records;

    for (int attempt = 0; attempt < 4; ++attempt) {
        snap_seq = store_.seq();
        std::set<std::string> kinds_to_scan;
        {
            std::lock_guard<std::mutex> kg(kinds_mu_);
            kinds_to_scan = known_kinds_;
        }
        for (const auto& [k, v] : store_.disk_kinds()) {
            if (!visible_kind(k)) continue;
            kinds_to_scan.insert(k);
            snap_kinds[k] = v;
        }
        std::map<store::RecordKey, store::Record> assembled;
        for (const auto& kind : kinds_to_scan) {
            if (!visible_kind(kind)) continue;
            for (auto& rec : store_.list(kind)) {
                snap_kinds[rec.kind] = rec.schema;
                assembled.emplace(store::RecordKey{rec.kind, rec.key}, std::move(rec));
            }
        }
        std::vector<store::WatchEvent> tail;
        if (!store_.poll_watches(snap_seq, tail).is_ok()) continue;
        for (const auto& ev : tail) {
            snap_seq = std::max(snap_seq, ev.tx_seq);
            if (!visible_kind(ev.kind)) continue;
            store::RecordKey rk{ev.kind, ev.key};
            if (ev.op == store::HistoryOp::Put) {
                snap_kinds[ev.kind] = ev.schema;
                assembled[rk] = store::Record{ev.kind, ev.key, ev.version, ev.schema, ev.value};
            } else {
                assembled.erase(rk);
            }
        }
        records.reserve(assembled.size());
        for (auto& [rk, rec] : assembled) {
            (void)rk;
            if (!opts_.text_session.empty() && rec.key != opts_.text_session) continue;
            if (rec.kind == kKindSessionTranscript && !wire::project_transcript(client.view, rec.value, !opts_.text_session.empty()))
                return Status::make(Code::Failed, "invalid stored transcript");
            records.push_back(std::move(rec));
        }
        break;
    }

    std::size_t chunk_cap = opts_.max_chunk_bytes > 0 ? opts_.max_chunk_bytes : kDefaultChunkBytes;
    std::vector<std::vector<store::Record>> chunks;
    std::size_t cur_bytes = 0;
    for (auto& rec : records) {
        std::size_t approx = 32u + rec.kind.size() + rec.key.size() + rec.value.size();
        if (chunks.empty() || (cur_bytes + approx > chunk_cap && !chunks.back().empty())) {
            chunks.emplace_back();
            cur_bytes = 0;
        }
        chunks.back().push_back(std::move(rec));
        cur_bytes += approx;
    }

    {
        store::Writer wb;
        wb.u64(snap_seq);
        wb.u32(static_cast<std::uint32_t>(chunks.size()));
        wb.u32(static_cast<std::uint32_t>(snap_kinds.size()));
        for (const auto& [k, sv] : snap_kinds) {
            wb.str(k);
            write_schema(wb, sv);
        }
        store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::SnapshotBegin, wb.out());
        Status s = send_frame_unlocked(kChannelState, std::move(frame));
        if (!s.is_ok()) return s;
    }

    std::uint32_t total_recs = 0;
    for (std::uint32_t idx = 0; idx < chunks.size(); ++idx) {
        store::Writer wc;
        wc.u64(snap_seq);
        wc.u32(idx);
        wc.u32(static_cast<std::uint32_t>(chunks[idx].size()));
        for (const auto& rec : chunks[idx]) {
            ++total_recs;
            wc.str(rec.kind);
            wc.str(rec.key);
            wc.u64(rec.version);
            write_schema(wc, rec.schema);
            wc.bytes(rec.value);
        }
        store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::SnapshotChunk, wc.out());
        Status s = send_frame_unlocked(kChannelState, std::move(frame));
        if (!s.is_ok()) return s;
    }

    {
        store::Writer we;
        we.u64(snap_seq);
        we.u32(total_recs);
        store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::SnapshotEnd, we.out());
        Status s = send_frame_unlocked(kChannelState, std::move(frame));
        if (!s.is_ok()) return s;
    }

    if (!opts_.text_session.empty() || client.view != TranscriptView::Full) {
        for (auto& chunk : chunks)
            for (auto& rec : chunk)
                if (rec.kind == kKindSessionTranscript) remember_projection(rec.key, std::move(rec.value));
    }
    client.stream_seq = snap_seq;
    client.scanned_seq = snap_seq;
    ++snapshots_sent_;
    return Status::ok();
}

Status ServerSync::send_delta_range(ClientSession& client, std::uint64_t after_seq) {
    if (after_seq != client.scanned_seq) clear_projection_cache();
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
        for (std::size_t k = i; k < j; ++k) {
            auto& ev = events[k];
            if (!visible_kind(ev.kind)) continue;
            if (!opts_.text_session.empty() && ev.key != opts_.text_session) {
                ev.kind.clear();
                continue;
            }
            if ((!opts_.text_session.empty() || client.view != TranscriptView::Full) && ev.kind == kKindSessionTranscript) {
                if (ev.op == store::HistoryOp::Put) {
                    if (!wire::project_transcript(client.view, ev.value, !opts_.text_session.empty()))
                        return Status::make(Code::Failed, "invalid transcript update");
                    // A growing hidden reply would otherwise resend all visible history on every token.
                    const auto prev = projected_.find(ev.key);
                    if (prev != projected_.end() && prev->second == ev.value) {
                        ev.kind.clear();
                        continue;
                    }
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

        if (!opts_.text_session.empty() || client.view != TranscriptView::Full) {
            for (std::size_t k = i; k < j; ++k) {
                auto& ev = events[k];
                if (ev.kind == kKindSessionTranscript && visible_kind(ev.kind))
                    remember_projection(ev.key, ev.op == store::HistoryOp::Put ? std::move(ev.value) : store::Bytes{});
            }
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
    UiBundleLink link;
    if (r.ok() && !r.done()) {
        if (!client_epoch || r.remaining() > 20)
            return Status::make(Code::Refused, "invalid UI bundle Hello");
        link.takes = true;
        link.hello = r.str();
        if (link.hello.size() > 16) return Status::make(Code::Refused, "invalid UI stamp");
    }
    if (view > TranscriptView::FoldPeers)
        return Status::make(Code::Refused, "unsupported transcript view");
    if (!r.ok() || !r.done() || client_id.empty()) return Status::make(Code::Refused, "malformed WindowHello");

    Status bs = check_and_bind_connection_unlocked(client_id);
    if (!bs.is_ok()) return bs;

    ClientSession& client = clients_[client_id];
    if (outbox_holds_unlocked(kChannelState)) {
        if (client.view == view) return Status::make(Code::Busy, "state reply pending");
        // The new snapshot replaces any unsent history, including the tail of
        // a partially sent snapshot. Preserve hello replies in FIFO order and
        // keep errors, command outcomes and blobs on their original channels.
        auto& queued = outbox_[kChannelState];
        queued.erase(std::remove_if(queued.begin(), queued.end(), [&](const auto& frame) {
            store::Reader header(frame);
            (void)header.u32();  // magic
            (void)header.u32();  // length
            SyncVersion version;
            if (!wire::read_version(header, version)) return false;
            const auto type = static_cast<wire::MsgType>(header.u8());
            if (type != wire::MsgType::SnapshotBegin && type != wire::MsgType::SnapshotChunk &&
                type != wire::MsgType::SnapshotEnd && type != wire::MsgType::DeltaBatch) return false;
            outbox_bytes_ -= frame.size();
            return true;
        }), queued.end());
    }
    // The third field is the acked watermark only on a hello with an epoch (a wire-2 window,
    // WindowSync::send_hello_unlocked). A wire-1 window sends no epoch, and its third field is
    // next_cmd_seq, which counts commands sent whether or not they were acked: it is not trusted,
    // as wire 1 never trusted it, so a command lost on the way is still run when resent.
    const bool has_watermark = client_epoch != 0;
    const bool already_known = !enter_epoch_unlocked(
        client, client_id, client_epoch, has_watermark ? std::optional<std::uint64_t>(last_cmd_seq) : std::nullopt);

    const std::uint64_t head = store_.seq();
    const std::uint64_t floor = store_.history_floor_seq();
    const bool changed_view = client.view != view;
    const auto owner = std::make_pair(client_id, client_epoch);
    // A hidden token can advance scanned_seq without advancing stream_seq.
    // Only reuse that work when the window confirms receipt of the exact
    // visible state. A lost delta must be replayed even if it is cached.
    const bool resume_projection = client_epoch != 0 && already_known && !changed_view &&
        !force_resync && projection_owner_ == owner && client.stream_seq == applied_seq &&
        client.scanned_seq >= applied_seq && client.scanned_seq <= head &&
        (view != TranscriptView::Full || !opts_.text_session.empty());
    if (!resume_projection) clear_projection_cache();
    projection_owner_ = owner;
    client.view = view;
    std::uint64_t resume_after = resume_projection ? client.scanned_seq : applied_seq;
    std::vector<store::WatchEvent> probe_events;
    const bool need_snap = changed_view || force_resync || applied_seq > head ||
        (!already_known && applied_seq == 0 && head > 0) ||
        (resume_after < head && !store_.poll_watches(resume_after, probe_events).is_ok());

    // A wire-2 window can skip invisible transactions. If the whole backlog
    // is invisible, the hello itself completes catch-up, with no delta due.
    std::uint64_t visible_head = head;
    if (!need_snap && applied_seq < head && client_epoch != 0) {
        bool hidden_only = true;
        for (auto& ev : probe_events) {
            if (!visible_kind(ev.kind) ||
                (!opts_.text_session.empty() && ev.key != opts_.text_session)) continue;
            if (resume_projection && ev.kind == kKindSessionTranscript && ev.op == store::HistoryOp::Put) {
                const auto prev = projected_.find(ev.key);
                if (prev != projected_.end() &&
                    wire::project_transcript(view, ev.value, !opts_.text_session.empty()) &&
                    prev->second == ev.value) continue;
            }
            hidden_only = false;
            break;
        }
        if (hidden_only) {
            visible_head = applied_seq;
            resume_after = head;
        }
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
        client.scanned_seq = resume_after;
        rs = send_delta_range(client, resume_after);
    }
    if (!rs.is_ok()) return rs;
    // The hello counts as seen only once its reply is queued (sent, or in the outbox ahead of
    // anything newer on sync.state). Commands that reached this server before it and were ahead
    // of the record run now, in the order they came, judged against the watermark.
    if (client.client_epoch == 0 || has_watermark) client.hello_seen = true;
    if (client.hello_seen) {
        stream_client_ = client_id;
        ui_link_ = std::move(link);
        ui_sent_stamp_.clear();
    }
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

// Every frame the server sends comes here. A frame the link refuses (its queue full: a slow
// window, a large snapshot) is kept and sent on a later tick, in order: nothing newer on that
// channel goes ahead of it. So no reply is ever lost to a full queue. Past max_outbox_bytes the
// window is not reading, and the link is dropped (drop_link_unlocked).
Status ServerSync::send_frame_unlocked(const std::string& ch, store::Bytes frame) {
    auto& q = outbox_[ch];
    if (q.empty()) {
        if (transport_.send(ch, frame.data(), frame.size()).is_ok()) return Status::ok();
        ++sends_deferred_;
    }
    if (opts_.max_outbox_bytes != 0 && outbox_bytes_ + frame.size() > opts_.max_outbox_bytes) {
        return drop_link_unlocked(outbox_bytes_ + frame.size());
    }
    outbox_bytes_ += frame.size();
    q.push_back(std::move(frame));
    return Status::ok();
}

void ServerSync::flush_outbox_unlocked() {
    for (auto& [ch, q] : outbox_) {
        while (!q.empty()) {
            if (!transport_.send(ch, q.front().data(), q.front().size()).is_ok()) break;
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
    clear_link_buffers_unlocked();
    // The connection is gone with the link: the next one may bind whichever client_id it carries.
    const std::uint64_t conn_id = current_link_unlocked();
    if (auto it = conn_to_client_.find(conn_id); it != conn_to_client_.end()) {
        if (auto lit = live_client_to_conn_.find(it->second); lit != live_client_to_conn_.end() && lit->second == conn_id) {
            live_client_to_conn_.erase(lit);
        }
        conn_to_client_.erase(it);
    }
    ++links_dropped_;
    std::fprintf(stderr, "nexus sync: %s\n", why);
    transport_.drop_link(why);
    return Status::make(Code::Closed, why);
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
    clear_projection_cache();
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
    // While acks wait in the outbox, read no more commands: their acks would only pile up.
    if (is_cmd && outbox_holds_unlocked(kChannelCmd)) return Status::ok();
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
        // Leave a complete blocked request at the front without buffering
        // further requests from a window that still isn't reading.
        if (ch == kChannelState && outbox_holds_unlocked(kChannelState) && fb.size() >= 8 &&
            fb.size() >= 12u + static_cast<std::size_t>(store::get_u32(fb.data() + 4))) break;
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
        // A pending view change must take effect before retrying queued state.
        // Other requests retain backpressure: one snapshot at most per link.
        if (ch == kChannelState && outbox_holds_unlocked(kChannelState)) {
            if (hdr.type == wire::MsgType::WindowHello) {
                const auto result = handle_hello(body);
                if (result.is_ok()) continue;
                if (result.code != Code::Busy) return result;
            }
            flush_outbox_unlocked();
            if (outbox_holds_unlocked(kChannelState)) {
                auto frame = wire::encode_frame(hdr.version, hdr.type, body);
                fb.insert(fb.begin(), frame.begin(), frame.end());
                break;
            }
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
            case wire::MsgType::UiBundle:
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
    ui_link_ = {};
    ui_sent_stamp_.clear();
    stream_client_.clear();
    // A dropped link may still have references to these queues on the call stack.
    for (auto& [ch, q] : outbox_) q.clear();
    outbox_bytes_ = 0;
    for (auto& [ch, fb] : rx_frames_) fb.buf.clear();
    // The window resends unanswered commands. Never judge an old link's held
    // commands against a later hello, even for the same client and epoch.
    // Retain the bounded projection until the next hello checks its owner and cursor.
    for (auto& [id, client] : clients_) {
        client.hello_seen = false;
        client.parked.clear();
        client.parked_bytes = 0;
    }
    stalled_cmd_.reset();
    buffered_conn_id_ = 0;
}

Status ServerSync::tick() {
    std::lock_guard<std::mutex> g(mu_);
    // The transport serves one link. Don't flush an old link's frames to its successor.
    const auto current_link = current_link_unlocked();
    if (buffered_conn_id_ && buffered_conn_id_ != current_link) clear_link_buffers_unlocked();
    buffered_conn_id_ = current_link;
    Status s = pump_channel(kChannelState);
    if (!s.is_ok()) return s;
    flush_outbox_unlocked();
    if (auto it = clients_.find(stream_client_); it != clients_.end()) {
        s = replay_parked_unlocked(it->second);
        if (!s.is_ok()) return s;
    }
    s = pump_channel(kChannelCmd);
    if (!s.is_ok()) return s;
    s = pump_channel(kChannelBlob);
    if (!s.is_ok()) return s;

    // The reliable state outbox owns retries. Hello negotiates a fresh baseline.
    if (!stream_client_.empty() && opts_.text_session.empty() && ui_bundle_ &&
        !outbox_holds_unlocked(kChannelState) && ui_link_.carries(ui_bundle_->stamp) &&
        ui_sent_stamp_ != ui_bundle_->stamp) {
        const auto& bytes = ui_bundle_->bytes;
        auto frame = wire::encode_frame(opts_.version, wire::MsgType::UiBundle,
            {reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
        s = send_frame_unlocked(kChannelState, std::move(frame));
        if (!s.is_ok()) return s;
        ui_sent_stamp_ = ui_bundle_->stamp;
    }

    // No new catch-up while sync.state's frames wait: the window is not reading them yet.
    if (!outbox_holds_unlocked(kChannelState)) {
        // A command can establish a session before its hello supplies a view.
        // Retained sessions for disconnected windows have no stream on this link.
        auto it = clients_.find(stream_client_);
        if (it != clients_.end() && it->second.hello_seen && it->second.scanned_seq < store_.seq()) {
            Status ds = send_delta_range(it->second, it->second.scanned_seq);
            if (!ds.is_ok()) return ds;
        }
    }
    flush_outbox_unlocked();
    return Status::ok();
}

Status ServerSync::save_handover(store::Bytes& out) const {
    std::lock_guard<std::mutex> g(mu_);
    store::Writer w;
    w.u32(wire::kHandoverMagic);
    wire::write_version(w, opts_.version);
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
    // Only the opted-in stream has this tail. A replacement engine publishes
    // its own applied policy, retaining the window's negotiated baseline.
    if (ui_link_.takes && bound != conn_to_client_.end() && bound->second == stream_client_) {
        w.str(ui_link_.hello);
        w.u8(ui_link_.sent ? 1 : 0);
        w.str(ui_sent_stamp_);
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
    if (!SyncVersion::compatible(opts_.version, ver)) {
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
    if (has_link) {
        saved_link = r.u64();
        bound = r.str();
    } else if (restored_clients.size() == 1) {
        // Older handovers had no binding. Only a single session is unambiguous.
        bound = restored_clients.begin()->first;
    }
    UiBundleLink restored_ui;
    std::string restored_stamp;
    if (has_link && r.ok() && !r.done()) {
        restored_ui.takes = true;
        restored_ui.hello = r.str();
        const auto sent = r.u8();
        restored_ui.sent = sent != 0;
        restored_stamp = r.str();
        if (sent > 1 || restored_ui.hello.size() > 16 || restored_stamp.size() > 16 || bound.empty())
            return Status::make(Code::Failed, "invalid UI bundle handover");
    }
    if (!r.ok() || !r.done()) return Status::make(Code::Failed, "corrupt server handover");

    std::lock_guard<std::mutex> g(mu_);
    clients_ = std::move(restored_clients);
    ui_link_ = std::move(restored_ui);
    ui_sent_stamp_ = std::move(restored_stamp);
    blobs_ = std::move(restored_blobs);
    projection_owner_ = {};
    clear_projection_cache();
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
std::uint64_t ServerSync::links_dropped() const { std::lock_guard<std::mutex> g(mu_); return links_dropped_; }
std::uint64_t ServerSync::executed_cmds() const { std::lock_guard<std::mutex> g(mu_); return executed_cmds_; }
std::uint64_t ServerSync::deduped_cmds() const { std::lock_guard<std::mutex> g(mu_); return deduped_cmds_; }
std::uint64_t ServerSync::snapshots_sent() const { std::lock_guard<std::mutex> g(mu_); return snapshots_sent_; }
std::uint64_t ServerSync::deltas_sent() const { std::lock_guard<std::mutex> g(mu_); return deltas_sent_; }

}  // namespace nexus::app::sync
