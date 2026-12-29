#include "transcript_log.h"
#include "wire.h"

#include <atomic>
#include <algorithm>
#include <string_view>
#include <charconv>
#include <cstdio>
#include <optional>

namespace nexus::app::sync {
namespace {

constexpr std::size_t kRxScratchBytes = 64u * 1024u;

Status stopped_store(const std::string& reason = {}) {
    return Status::make(Code::Failed, reason.empty() ? "sync stopped because the store failed" : reason);
}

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
        const auto* next = i + 1 < entries.size() ? &entries[i + 1] : nullptr;
        if (!transcript_visible_in(view, e, e.sealed && fold_shows_peer_reply(e, next, open))) continue;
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

void ServerSync::set_blob_resolver(BlobResolver resolver) {
    std::lock_guard<std::mutex> g(mu_);
    blob_resolver_ = std::move(resolver);
}

std::size_t ServerSync::blobs_awaited() const {
    std::lock_guard<std::mutex> g(mu_);
    return blobs_awaited_.size();
}

bool ServerSync::blob_awaited(const std::string& blob_id) const {
    std::lock_guard<std::mutex> g(mu_);
    return blobs_awaited_.count(blob_id) != 0;
}

bool ServerSync::holds_blob(const std::string& blob_id) const {
    std::lock_guard<std::mutex> g(mu_);
    return blobs_.count(blob_id) != 0;
}

void ServerSync::set_upload_receiver(UploadReceiver receiver) {
    std::lock_guard<std::mutex> g(mu_);
    upload_receiver_ = std::move(receiver);
}

std::size_t ServerSync::uploads_arriving() const {
    std::lock_guard<std::mutex> g(mu_);
    return uploads_arriving_.size();
}

std::size_t ServerSync::uploads_awaited() const {
    std::lock_guard<std::mutex> g(mu_);
    return uploads_awaited_.size();
}

bool ServerSync::upload_awaited(std::uint64_t upload_id) const {
    std::lock_guard<std::mutex> g(mu_);
    return uploads_awaited_.count(upload_id) != 0;
}

std::uint64_t ServerSync::take_awaited_upload_unlocked(std::uint64_t ticket) {
    for (auto it = uploads_awaited_.begin(); it != uploads_awaited_.end(); ++it) {
        if (it->second != ticket) continue;
        const std::uint64_t id = it->first;
        uploads_awaited_.erase(it);
        return id;
    }
    return 0;
}

Status ServerSync::place_upload(std::uint64_t ticket, const std::string& path) {
    std::lock_guard<std::mutex> g(mu_);
    const std::uint64_t upload_id = take_awaited_upload_unlocked(ticket);
    if (upload_id == 0) return Status::ok();
    if (path.empty()) return send_upload_answer_unlocked(upload_id, wire::kUploadRefused, 0, "unwritable");
    return send_upload_answer_unlocked(upload_id, wire::kUploadPlaced, 0, path);
}

Status ServerSync::refuse_upload(std::uint64_t ticket, const std::string& reason) {
    std::lock_guard<std::mutex> g(mu_);
    const std::uint64_t upload_id = take_awaited_upload_unlocked(ticket);
    if (upload_id == 0) return Status::ok();
    return send_upload_answer_unlocked(upload_id, wire::kUploadRefused, 0,
                                       reason.empty() ? std::string("unsupported") : reason);
}

Status ServerSync::send_upload_answer_unlocked(std::uint64_t upload_id, std::uint8_t state, std::uint64_t received,
                                               const std::string& text) {
    store::Writer w;
    w.u64(upload_id);
    w.u8(state);
    w.u64(received);
    w.str(text);
    store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::UploadAnswer, w.out());
    return send_frame_unlocked(kChannelBlob, std::move(frame));
}

Status ServerSync::handle_upload_chunk(store::ByteSpan body) {
    store::Reader r(body);
    const std::uint64_t id = r.u64();
    std::string session = r.str();
    std::string name = r.str();
    const std::uint64_t total = r.u64();
    const std::uint64_t offset = r.u64();
    store::Bytes data = r.bytes();
    if (!r.ok() || !r.done() || id == 0) return Status::make(Code::Refused, "malformed UploadChunk");
    auto refuse = [&](const char* code) {
        uploads_arriving_.erase(id);
        return send_upload_answer_unlocked(id, wire::kUploadRefused, 0, code);
    };
    // A chunk for an upload whose answer is owed gets no answer of its own: one answer per id, the receiver's.
    if (uploads_awaited_.count(id) != 0) return Status::ok();
    if (session.empty() || session.size() > kMaxUploadSessionBytes || name.empty() ||
        name.size() > kMaxUploadNameBytes || data.size() > kUploadChunkBytes) {
        return refuse("malformed-upload");
    }
    if (total > kMaxUploadBytes) return refuse("too-large");
    auto it = uploads_arriving_.find(id);
    if (it == uploads_arriving_.end()) {
        if (offset != 0) return refuse("malformed-upload");
        UploadArriving fresh;
        fresh.session = std::move(session);
        fresh.name = std::move(name);
        fresh.total = total;
        it = uploads_arriving_.emplace(id, std::move(fresh)).first;
    } else if (it->second.session != session || it->second.name != name || it->second.total != total ||
               offset != it->second.bytes.size()) {
        return refuse("malformed-upload");
    }
    UploadArriving& up = it->second;
    if (data.size() > up.total - up.bytes.size()) return refuse("malformed-upload");
    up.bytes.insert(up.bytes.end(), data.begin(), data.end());
    std::size_t arriving = 0;
    for (const auto& [other, file] : uploads_arriving_) arriving += file.bytes.size() + 1024u;
    if (opts_.max_arriving_bytes != 0 && arriving > opts_.max_arriving_bytes) {
        uploads_arriving_.clear();
        const std::string why = "the window began more files than it sends";
        transport_.drop_link(why);
        return Status::make(Code::Closed, why);
    }
    if (up.bytes.size() < up.total) {
        return send_upload_answer_unlocked(id, wire::kUploadMore, up.bytes.size(), std::string());
    }
    Upload whole;
    whole.id = id;
    // One count for the process: a job may outlive its link, and this ServerSync too.
    static std::atomic<std::uint64_t> last_ticket{0};
    const std::uint64_t ticket = ++last_ticket;
    whole.ticket = ticket;
    whole.session = std::move(up.session);
    whole.name = std::move(up.name);
    whole.bytes = std::move(up.bytes);
    uploads_arriving_.erase(it);
    UploadDecision decision;
    if (upload_receiver_) decision = upload_receiver_(std::move(whole));
    if (decision.later) {
        uploads_awaited_.emplace(id, ticket);
        return Status::ok();
    }
    return send_upload_answer_unlocked(id, wire::kUploadRefused, 0,
                                       decision.refusal.empty() ? std::string("unsupported") : decision.refusal);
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
    } else if (opts_.claim) {
        if (!opts_.claim(client_id)) {
            emit_sync_error(Code::Refused, "client_id belongs to another window");
            return Status::make(Code::Refused, "client_id belongs to another window");
        }
        // Another ServerSync may have run this window's commands since this one read their record.
        clients_.erase(client_id);
        if (stream_client_ == client_id) stream_client_.clear();
        load_durable_dedup_unlocked();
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
            out.spillover_acks.push_back(std::move(ev));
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
            // Its key is a window's id, which no log is told.
            std::fprintf(stderr, "ServerSync: a corrupt durable dedup record; failing closed\n");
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

namespace {
// Bytes the server keeps for the acks of a session it has sent and the window has not reported.
template <class Session>
std::size_t unreported_ack_bytes(const Session& c) {
    std::size_t n = 0;
    for (const auto* list : {&c.recent_acks, &c.spillover_acks}) {
        for (const auto& a : *list) n += 32u + a.payload.size();
    }
    return n;
}
}  // namespace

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

// Stage the durable dedup record for this epoch. Erase drained older epochs of this client_id and
// trim acknowledged outcomes from undrained ones. There is no count bound (row 3.9; v1 has none):
// a drained record keeps no ack, only its last seq, so a replay of a delivered seq under the same
// epoch (a cold restart) is refused rather than run again. Disconnected windows can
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
    if (is_internal_sync_kind(kind)) return false;
    // How far a session's prompts are applied goes wherever its transcript does: it says what that holds. So do the
    // transcript's entry records and growth pieces (transcript_log.h).
    if (kind == kKindSessionPromptsApplied || kind == kKindSessionTranscriptEntry || kind == kKindSessionTranscriptGrowth) {
        kind = kKindSessionTranscript;
    }
    return !opts_.expose_kind || opts_.expose_kind(kind);
}

bool ServerSync::project_head(const ClientSession& client, store::Bytes& value) const {
    const bool text_only = !opts_.text_session.empty();
    if (transcript_head_format(store::ByteSpan(value.data(), value.size())) != kTranscriptHeadFormat)
        return project_transcript(client.view, value, text_only);
    TranscriptHead head;
    if (text_only && !decode_transcript_head(store::ByteSpan(value.data(), value.size()), head)) return false;
    // A text listener's head is made from the entries the store holds now; a later head brings it
    // up to date, as each head of a session is projected again from the store as it comes.
    return project_transcript_head(client.view, text_only, value, [&](std::uint64_t seq) {
        std::optional<store::Bytes> out;
        if (auto rec = store_.get(kKindSessionTranscriptEntry, transcript_entry_key(head.session_id, seq)))
            out = std::move(rec->value);
        return out;
    });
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
    blobs_awaited_.erase(blob_id);
    bool any_peer = false;
    for (const auto& [id, cs] : clients_) {
        (void)id;
        any_peer = any_peer || cs.initialized;
    }
    if (any_peer) return send_blob_payload(blob_id, copy);
    return Status::ok();
}

Status ServerSync::answer_blob(const std::string& blob_id, store::ByteSpan data) {
    if (blob_id.empty()) return Status::make(Code::Refused, "empty blob_id");
    const store::Bytes copy(data.begin(), data.end());
    std::lock_guard<std::mutex> g(mu_);
    if (blobs_awaited_.erase(blob_id) == 0) return Status::ok();   // no request waits: a new link's asks again
    bool any_peer = false;
    for (const auto& [id, cs] : clients_) {
        (void)id;
        any_peer = any_peer || cs.initialized;
    }
    return any_peer ? send_blob_payload(blob_id, copy) : Status::ok();
}

Status ServerSync::refuse_blob(const std::string& blob_id, const std::string& reason) {
    std::lock_guard<std::mutex> g(mu_);
    const auto awaited = blobs_awaited_.find(blob_id);
    if (awaited == blobs_awaited_.end()) return Status::ok();
    const bool reads_refusal = awaited->second;
    blobs_awaited_.erase(awaited);
    bool any_peer = false;
    for (const auto& [id, cs] : clients_) {
        (void)id;
        any_peer = any_peer || cs.initialized;
    }
    if (!any_peer) return Status::ok();
    return send_blob_refusal_unlocked(blob_id, reason, reads_refusal);
}

Status ServerSync::send_blob_refusal_unlocked(const std::string& blob_id, const std::string& reason,
                                              bool reads_refusal) {
    const std::string code = reason.empty() ? std::string("not-found") : reason;
    // A window of wire 2.0 cannot read BlobRefused: it gets the SyncError it always got.
    if (!reads_refusal) {
        emit_sync_error(Code::NotFound, "blob not found: " + blob_id);
        return Status::ok();
    }
    store::Writer w;
    w.str(blob_id);
    w.str(code);
    store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::BlobRefused, w.out());
    return send_frame_unlocked(kChannelBlob, std::move(frame));
}

void ServerSync::emit_sync_error(Code code, const std::string& msg) {
    store::Writer w;
    w.u32(static_cast<std::uint32_t>(code));
    w.str(msg);
    store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::SyncError, w.out());
    send_frame_unlocked(kChannelState, std::move(frame));
}

// Keeps each transcript's newest entries (v1 tailOf, src/sync/sessions.cpp:359) and says where they start.
void ServerSync::leave_out_older_entries(std::map<store::RecordKey, store::Record>& assembled,
                                         std::map<std::uint64_t, std::uint64_t>& first) {
    std::uint64_t session = 0;
    std::size_t count = 0, bytes = 0;
    bool full = false;
    // The entry records lie together, each session's in order of position: from the last back.
    auto it = assembled.lower_bound(store::RecordKey{std::string(kKindSessionTranscriptEntry) + '\x01', {}});
    while (it != assembled.begin()) {
        --it;
        if (it->first.kind != kKindSessionTranscriptEntry) break;
        std::uint64_t sid = 0, seq = 0;
        if (!parse_transcript_entry_key(it->first.key, sid, seq)) continue;
        if (sid != session) {
            session = sid;
            count = bytes = 0;
            full = false;
        }
        // The rule is of text: an entry record is 31 bytes and its text (transcript_log.cpp write_body).
        const std::size_t size = it->second.value.size() - std::min<std::size_t>(it->second.value.size(), 31u);
        if (!full && count != 0 && (count >= kHistoryTailEntries || bytes + size > kHistoryTailBytes)) {
            full = true;
            first[sid] = seq + 1;
        }
        if (full) {
            it = assembled.erase(it);
            continue;
        }
        ++count;
        bytes += size;
    }
}

// The entries just before the window's first, at most a page: v1 Hub::historyPage, from the near end.
Status ServerSync::handle_history_request(store::ByteSpan body) {
    store::Reader r(body);
    const std::string client_id = r.str();
    const std::uint64_t sid = r.u64();
    const std::uint64_t before = r.u64();
    if (!r.ok() || !r.done() || client_id.empty() || sid == 0 || before == 0)
        return Status::make(Code::Refused, "malformed HistoryRequest");
    Status bs = check_and_bind_connection_unlocked(client_id);
    if (!bs.is_ok()) return bs;
    auto it = clients_.find(client_id);
    if (stream_client_ != client_id || it == clients_.end() || !it->second.tails || !opts_.text_session.empty() ||
        !visible_kind(kKindSessionTranscriptEntry))
        return Status::ok();    // no hello of this link asked for tails: there is nothing before what it was sent
    ClientSession& client = it->second;
    // The page is of the store as it is now, so the window is brought to now first: a page ahead of the changes
    // still to come would be undone by them (AppTranscriptHistory.tla, witness pageahead).
    if (client.scanned_seq < store_.seq()) {
        Status ds = send_delta_range(client, client.scanned_seq);
        if (!ds.is_ok()) return ds;
    }
    std::vector<store::Record> page;
    std::size_t bytes = 0;
    std::uint64_t first = before;
    while (first > 1 && before - first < kHistoryPageEntries) {
        auto rec = store_.get(kKindSessionTranscriptEntry, transcript_entry_key(sid, first - 1));
        if (!rec) break;    // the transcript is shorter than the window thought: the head it was just sent says so
        if (first != before && bytes + rec->value.size() > kHistoryPageBytes) break;
        bytes += rec->value.size();
        --first;
        if (transcript_entry_visible(client.view, store::ByteSpan(rec->value.data(), rec->value.size())))
            page.push_back(std::move(*rec));
    }
    store::Writer w;
    w.u64(client.stream_seq);
    w.u64(sid);
    w.u64(before);
    w.u64(first);
    w.u32(static_cast<std::uint32_t>(page.size()));
    for (const auto& rec : page) {
        w.str(rec.key);
        w.u64(rec.version);
        write_schema(w, rec.schema);
        w.bytes(rec.value);
    }
    return send_frame_unlocked(kChannelState, wire::encode_frame(opts_.version, wire::MsgType::HistoryPage, w.out()));
}

Status ServerSync::send_snapshot(ClientSession& client) {
    snapshot_this_tick_ = true;
    client.last_transcript.reset();
    std::uint64_t snap_seq = 0;
    std::map<std::string, store::SchemaVersion> snap_kinds;
    std::vector<store::Record> records;
    std::map<std::uint64_t, std::uint64_t> history_first;

    bool whole = false;
    for (int attempt = 0; attempt < 4 && !whole; ++attempt) {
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
        if (client.tails && opts_.text_session.empty()) leave_out_older_entries(assembled, history_first);
        records.reserve(assembled.size());
        for (auto& [rk, rec] : assembled) {
            (void)rk;
            if (!opts_.text_session.empty() && rec.key != opts_.text_session) continue;
            if (rec.kind == kKindSessionTranscript && !project_head(client, rec.value))
                return Status::make(Code::Failed, "invalid stored transcript");
            if (rec.kind == kKindSessionTranscriptEntry &&
                !transcript_entry_visible(client.view, store::ByteSpan(rec.value.data(), rec.value.size())))
                continue;
            if (rec.kind == kKindSessionTranscriptGrowth &&
                !transcript_growth_visible(client.view, store::ByteSpan(rec.value.data(), rec.value.size())))
                continue;
            records.push_back(std::move(rec));
        }
        whole = true;
    }
    // A window takes a snapshot for everything there is, so none is sent that is not: it keeps what it had and asks again.
    if (!whole) return Status::make(Code::Failed, "the store changed while a snapshot was read");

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

    if (!history_first.empty()) {
        store::Writer wf;
        wf.u32(static_cast<std::uint32_t>(history_first.size()));
        for (const auto& [sid, first] : history_first) {
            wf.u64(sid);
            wf.u64(first);
        }
        store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::HistoryFloors, wf.out());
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

    client.stream_seq = snap_seq;
    client.scanned_seq = snap_seq;
    ++snapshots_sent_;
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
            if (ev.kind == kKindSessionTranscriptGrowth && ev.op == store::HistoryOp::Put &&
                !transcript_growth_visible(client.view, store::ByteSpan(ev.value.data(), ev.value.size()))) {
                // Not sent at all: the head this view gets counts no pieces, so one the window still holds from
                // an older reply is never read, and its erase is sent as any other.
                ev.kind.clear();
                continue;
            }
            if (client.view != TranscriptView::Full && ev.kind == kKindSessionTranscriptEntry &&
                ev.op == store::HistoryOp::Put &&
                !transcript_entry_visible(client.view, store::ByteSpan(ev.value.data(), ev.value.size()))) {
                // Hidden from this view: the window drops whatever it held at this position.
                ev.op = store::HistoryOp::Erase;
                ev.value.clear();
            }
            if ((!opts_.text_session.empty() || client.view != TranscriptView::Full) && ev.kind == kKindSessionTranscript) {
                if (ev.op == store::HistoryOp::Put) {
                    if (!project_head(client, ev.value))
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
    const std::uint8_t view_byte = r.ok() && !r.done() ? r.u8() : std::uint8_t{0};
    const bool tails = (view_byte & kHelloTailBit) != 0;
    const auto view = static_cast<TranscriptView>(view_byte & static_cast<std::uint8_t>(~kHelloTailBit));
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
    if (store_.failed()) return stopped_store();

    std::uint64_t head = store_.seq();
    std::uint64_t floor = store_.history_floor_seq();
    std::vector<store::WatchEvent> probe_events;
    const bool history_truncated =
        (applied_seq < head) && !store_.poll_watches(applied_seq, probe_events).is_ok();
    const bool changed_view = client.view != view;
    client.view = view;
    client.tails = tails;
    client.app_version.clear();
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

// Shown to an AI as it is (nexus_version), so it is a version's letters and no more.
Status ServerSync::handle_window_version(store::ByteSpan body) {
    store::Reader r(body);
    const std::string client_id = r.str();
    std::string version = r.str();
    const bool plain = !version.empty() && version.size() <= kMaxWindowVersionBytes &&
                       std::all_of(version.begin(), version.end(), [](unsigned char c) {
                           return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' ||
                                  c == '-' || c == '+' || c == '_';
                       });
    if (!r.ok() || !r.done() || client_id.empty() || !plain) return Status::make(Code::Refused, "malformed WindowVersion");
    Status bs = check_and_bind_connection_unlocked(client_id);
    if (!bs.is_ok()) return bs;
    const auto it = clients_.find(client_id);
    if (stream_client_ == client_id && it != clients_.end()) it->second.app_version = std::move(version);
    return Status::ok();
}

// Run a session's held commands, oldest first, now that its hello is in. Each leaves the queue as
// it is judged; should one fail, the rest stay held and tick() replays them, so none is dropped. A tick
// takes its share of them, and sync.cmd is not read before the last of them is judged (pump_channel).
Status ServerSync::replay_parked_unlocked(ClientSession& client) {
    for (int done = 0; client.hello_seen && !client.parked.empty(); ++done) {
        if (share_over_unlocked(done)) {
            more_ = true;
            break;
        }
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
    if (store_.failed()) return stopped_store();
    bytes_sent_ += frame.size();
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

Status ServerSync::flush_outbox_unlocked() {
    if (store_.failed()) return stopped_store();
    for (auto& [ch, q] : outbox_) {
        while (!q.empty()) {
            if (store_.failed()) return stopped_store();
            if (!transport_.send(ch, q.front().data(), q.front().size()).is_ok()) break;
            outbox_bytes_ -= std::min(outbox_bytes_, q.front().size());
            q.pop_front();
        }
    }
    return Status::ok();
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
    return drop_link_why_unlocked("outbox-full", why);
}

bool ServerSync::ack_bound_passed(const ClientSession& client) const {
    return client.client_epoch != 0 && opts_.max_unreported_ack_bytes != 0 &&
           unreported_ack_bytes(client) > opts_.max_unreported_ack_bytes;
}

Status ServerSync::drop_for_unreported_acks_unlocked(const ClientSession& client) {
    ++unreported_ack_drops_;
    char why[220];
    std::snprintf(why, sizeof why,
                  "sync acks the window has not reported come to %zu bytes, past max_unreported_ack_bytes=%zu",
                  unreported_ack_bytes(client), opts_.max_unreported_ack_bytes);
    return drop_link_why_unlocked("unreported-acks", why);
}

std::size_t ServerSync::held_ack_bytes(const std::string& client_id) const {
    std::lock_guard<std::mutex> g(mu_);
    const auto it = clients_.find(client_id);
    return it == clients_.end() ? 0 : unreported_ack_bytes(it->second);
}

std::size_t ServerSync::held_acks(const std::string& client_id) const {
    std::lock_guard<std::mutex> g(mu_);
    const auto it = clients_.find(client_id);
    return it == clients_.end() ? 0 : it->second.recent_acks.size() + it->second.spillover_acks.size();
}

std::uint64_t ServerSync::unreported_ack_drops() const {
    std::lock_guard<std::mutex> g(mu_);
    return unreported_ack_drops_;
}

Status ServerSync::drop_link_why_unlocked(const char* cause, const std::string& detail) {
    if (store_.failed()) return stopped_store();
    const std::string why = std::string("sync link dropped (") + cause + "): " + detail;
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
    std::fprintf(stderr, "nexus sync: %s\n", why.c_str());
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
    if (store_.failed()) return stopped_store();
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
    bool appended_ack = false;  // this command added an ack (not a resend answered from the list)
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
    } else if ((cmd.cmd_seq > client.last_cmd_seq + 1 || ack_bound_passed(client)) && !client.hello_seen &&
               client.client_epoch != 0) {
        // The epoch was entered by a command, before its hello (sync.state and sync.cmd are not
        // ordered against each other). The record may lag the window's watermark, so this is not
        // known to be out of order: hold it unanswered and judge it once the hello's watermark is
        // in (handle_hello). Past the byte bound it is not taken at all: the caller
        // stops reading sync.cmd here, and this command and all behind it wait in the transport
        // until the hello lets them be judged in order. Nothing is dropped or answered early, and
        // the window, whose hello is already on its way, has nothing to resend. (A wire-1 window
        // has no watermark, so its commands are judged at once, as wire 1 did.) A next command that
        // finds the session past max_unreported_ack_bytes before this link's hello is held the same
        // way: the hello on its way may lower the count, so it is judged after it.
        const std::size_t sz = body.size();
        const bool room = client.parked.empty() || client.parked_bytes + sz <= opts_.max_parked_bytes_per_client;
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
    } else if (ack_bound_passed(client)) {
        // Already past the bound after this link's hello (the window's watermark has not moved since
        // the last drop): the new command is not run, so the acks held never grow past one command
        // beyond the bound. The window resends it on the next link, after a hello whose watermark
        // trims the list.
        return drop_for_unreported_acks_unlocked(client);
    } else {
        auto append_ack = [&](ClientSession& cs, const CommandResult& r_in) {
            appended_ack = true;
            cs.last_cmd_seq = cmd.cmd_seq;
            cs.recent_acks.push_back(r_in);
            while (cs.recent_acks.size() > opts_.max_cmd_history_per_client) {
                CommandResult evicted = std::move(cs.recent_acks.front());
                cs.recent_acks.pop_front();
                cs.spillover_acks.push_back(std::move(evicted));
            }
            // A wire-1 window never reports what it received, so its oldest acks go past the bound.
            if (cs.client_epoch == 0 && opts_.max_unreported_ack_bytes != 0) {
                while (!cs.spillover_acks.empty() && unreported_ack_bytes(cs) > opts_.max_unreported_ack_bytes)
                    cs.spillover_acks.pop_front();
            }
        };
        // Single atomic transaction: command effect + per-(client_id, client_epoch) durable dedup record.
        ClientSession next_cs = client;
        std::vector<std::pair<std::string, std::uint64_t>> dropped;
        bool staged_success = false;
        store::Status tx_st = store_.transact([&](store::Transaction& tx) -> store::Status {
            res = CommandResult{};
            res.cmd_seq = cmd.cmd_seq;
            if (cmd_handler_) {
                SyncCommand named = cmd;
                if (opts_.public_name) named.public_name = opts_.public_name(cmd.client_id, client.client_epoch);
                store::Status hst = cmd_handler_(named, tx, res);
                res.cmd_seq = cmd.cmd_seq;
                if (!hst.is_ok()) return hst;
            } else {
                res.accepted = false;
                res.code = static_cast<std::uint32_t>(Code::Refused);
            }
            next_cs = client;
            append_ack(next_cs, res);
            staged_success = res.accepted;
            return write_dedup_unlocked(tx, next_cs, dropped);
        });
        if (store_.failed()) {
            // Fail stop (row 3.8, ENG-4, SYNC-1): the store failed with this commit, and when its outcome is
            // uncertain the command may be durable. No ack: the engine exits, and after the restart the window's
            // resend gets the durable answer from the dedup record, or runs the command if it never landed.
            return stopped_store(tx_st.message());
        }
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
            // The handler staged a success, possibly a binary receipt. A refused batch never published it.
            if (staged_success && tx_st.code() == store::Status::Code::Refused) {
                const auto& why = tx_st.message();
                if (why.empty()) {
                    constexpr std::string_view fallback = "The store refused the command. Nothing was saved.";
                    res.payload.assign(fallback.begin(), fallback.end());
                } else {
                    res.payload.clear();  // use the store's reason below
                }
            }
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
            if (store_.failed()) return stopped_store(rec_st.message());
            client = std::move(next_cs);
            // If even the record cannot be written, the seq is consumed in memory only. After a
            // restart the durable record lags by this seq, and the window's hello watermark
            // (which counts this acked seq) lifts the server past it: see enter_epoch_unlocked.
            if (rec_st.is_ok()) commit_dedup_unlocked(client, dropped);
        }
    }

    // A wire-2 window that has not reported past max_unreported_ack_bytes: drop the link. The command
    // ran and its outcome is in the record, so the resend on the next link is answered from it; the
    // hello there carries the window's watermark and trims the list. Reading is never stopped, since
    // the report itself would come on sync.cmd.
    if (appended_ack && ack_bound_passed(client)) return drop_for_unreported_acks_unlocked(client);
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

Status ServerSync::handle_blob_request(store::ByteSpan body, const SyncVersion& asker) {
    store::Reader r(body);
    std::string blob_id = r.str();
    if (!r.ok() || !r.done() || blob_id.empty()) return Status::make(Code::Refused, "malformed BlobRequest");
    auto it = blobs_.find(blob_id);
    if (it != blobs_.end()) return send_blob_payload(blob_id, it->second);
    // Already awaited: the one answer coming serves this request too.
    if (blobs_awaited_.count(blob_id) != 0) return Status::ok();
    const bool reads_refusal =
        asker.wire_major > kWireMajor || (asker.wire_major == kWireMajor && asker.wire_minor >= kWireMinorBlobRefused);
    // Longer than any path with its session. An AI's reply can name one, and the person's window then asks for it: it is
    // answered as any image that cannot be shown, never an error of the link. Nothing of it is kept.
    if (blob_id.size() > kMaxBlobIdBytes) return send_blob_refusal_unlocked(blob_id, "path-too-long", reads_refusal);
    BlobResolution resolution;
    if (blob_resolver_) resolution = blob_resolver_(blob_id);
    if (resolution.later) {
        blobs_awaited_.emplace(blob_id, reads_refusal);
        return Status::ok();
    }
    return send_blob_refusal_unlocked(blob_id, resolution.refusal, reads_refusal);
}

Status ServerSync::pump_channel(const std::string& ch) {
    std::uint8_t scratch[kRxScratchBytes];
    auto& fb = rx_frames_[ch].buf;
    std::size_t taken = 0;      // of fb, dropped from it once, whichever way this ends
    struct Drop {
        std::vector<std::uint8_t>& buf;
        std::size_t& n;
        ~Drop() { buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(std::min(n, buf.size()))); }
    } drop{fb, taken};
    const bool is_cmd = ch == kChannelCmd;
    // While acks wait in the outbox, read no more commands: their acks would only pile up. Nor,
    // while sync.state frames wait, any hello or resync request: each would queue another
    // snapshot behind the one the window has not read.
    if (is_cmd && outbox_holds_unlocked(kChannelCmd)) return Status::ok();
    if (ch == kChannelState && outbox_holds_unlocked(kChannelState)) return Status::ok();
    if (is_cmd) {
        const auto it = clients_.find(stream_client_);
        if (it != clients_.end() && it->second.hello_seen && !it->second.parked.empty()) {
            more_ = true;       // commands that came before these are still held: they go first
            return Status::ok();
        }
    }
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
        more_ = more_ || iter == 63;     // the transport may hold more than one step reads
        if (fb.size() > kMaxFrameBytes + 64u) {
            fb.clear();
            return Status::make(Code::Failed, "rx frame buffer exceeded limit");
        }
    }

    const std::uint64_t sent_before = bytes_sent_;
    for (int frames = 0;; ++frames) {
        // One step's share of what a window sends (kMsPerTick, sync.h): the rest is for the next, and more_to_read says
        // that there is one. A whole snapshot is sync.state's share by itself.
        if (share_over_unlocked(frames) || (ch == kChannelState && snapshot_this_tick_) ||
            bytes_sent_ - sent_before > kBytesPerTick) {
            more_ = more_ || taken < fb.size();
            break;
        }
        // A hello just read may have queued a snapshot: the rest of sync.state waits behind it.
        if (ch == kChannelState && outbox_holds_unlocked(kChannelState)) break;
        wire::FrameHeader hdr;
        store::Bytes body;
        bool got_frame = false;
        Status ps = wire::pop_frame_at(fb, taken, hdr, body, got_frame);
        if (!ps.is_ok()) {
            fb.clear();
            return ps;
        }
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
            case wire::MsgType::HistoryRequest: hs = handle_history_request(body); break;
            case wire::MsgType::BlobRequest: hs = handle_blob_request(body, hdr.version); break;
            case wire::MsgType::UploadChunk: hs = handle_upload_chunk(body); break;
            case wire::MsgType::CommandWatermark: hs = handle_watermark(body); break;
            case wire::MsgType::WindowVersion: hs = handle_window_version(body); break;
            case wire::MsgType::ServerHello:
            case wire::MsgType::SnapshotBegin:
            case wire::MsgType::SnapshotChunk:
            case wire::MsgType::SnapshotEnd:
            case wire::MsgType::DeltaBatch:
            case wire::MsgType::CommandAck:
            case wire::MsgType::BlobChunk:
            case wire::MsgType::SyncError:
            case wire::MsgType::BlobRefused:
            case wire::MsgType::UploadAnswer:
            case wire::MsgType::HistoryFloors:
            case wire::MsgType::HistoryPage:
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
    // The window's uploads on the old link failed there ("link-lost"): nothing more arrives for them and no
    // answer goes to the new link.
    uploads_arriving_.clear();
    uploads_awaited_.clear();
    buffered_conn_id_ = 0;
}

Status ServerSync::tick() {
    std::lock_guard<std::mutex> g(mu_);
    // The transport serves one link. Don't flush an old link's frames to its successor.
    const auto current_link = current_link_unlocked();
    if (buffered_conn_id_ && buffered_conn_id_ != current_link) clear_link_buffers_unlocked();
    buffered_conn_id_ = current_link;
    if (const auto flushed = flush_outbox_unlocked(); !flushed.is_ok()) return flushed;
    more_ = false;
    snapshot_this_tick_ = false;
    if (opts_.now_ms) tick_began_ = opts_.now_ms();
    Status s = pump_channel(kChannelState);
    if (!s.is_ok()) return s;
    if (auto it = clients_.find(stream_client_); it != clients_.end()) {
        s = replay_parked_unlocked(it->second);
        if (!s.is_ok()) return s;
    }
    s = pump_channel(kChannelCmd);
    if (!s.is_ok()) return s;
    s = pump_channel(kChannelBlob);
    if (!s.is_ok()) return s;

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
    return flush_outbox_unlocked();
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
        w.u8(static_cast<std::uint8_t>((cs.hello_seen ? 1u : 0u) | (static_cast<unsigned>(cs.view) << 1) |
                                       (cs.tails ? kHelloTailBit : 0u)));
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
                cs.spillover_acks.push_back(std::move(ev));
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
            const bool tails = (flags & kHelloTailBit) != 0;
            const auto view = static_cast<TranscriptView>((flags & static_cast<unsigned>(~kHelloTailBit & 0xFF)) >> 1);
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
                it->second.tails = tails;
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
    return Status::ok();
}

bool ServerSync::has_client(const std::string& id) const { std::lock_guard<std::mutex> g(mu_); return clients_.count(id) > 0; }
std::vector<ServerSync::ConnectedClient> ServerSync::connected_clients() const {
    std::lock_guard<std::mutex> g(mu_);
    std::vector<ConnectedClient> out;
    out.reserve(live_client_to_conn_.size());
    for (const auto& [id, conn] : live_client_to_conn_) {
        if (id.empty() || conn == 0) continue;
        const auto it = clients_.find(id);
        const std::uint64_t epoch = it == clients_.end() ? 0 : it->second.client_epoch;
        out.push_back({opts_.public_name ? opts_.public_name(id, epoch) : id,
                       it == clients_.end() ? std::string() : it->second.app_version});
    }
    return out;
}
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
std::size_t ServerSync::drained_dedup_acks() const {
    std::lock_guard<std::mutex> g(mu_);
    std::size_t n = 0;
    for (const auto& [k, rec] : durable_dedup_) {
        if (is_drained(rec.drained, rec.last_cmd_seq)) n += rec.recent_acks.size() + rec.spillover_acks.size();
    }
    return n;
}
std::size_t ServerSync::durable_dedup_records() const { std::lock_guard<std::mutex> g(mu_); return durable_dedup_.size(); }
std::size_t ServerSync::held_cmds(const std::string& client_id) const {
    std::lock_guard<std::mutex> g(mu_);
    const auto it = clients_.find(client_id);
    return it == clients_.end() ? 0 : it->second.parked.size();
}
std::uint64_t ServerSync::cmd_read_stalls() const { std::lock_guard<std::mutex> g(mu_); return cmd_read_stalls_; }
std::uint64_t ServerSync::sends_deferred() const { std::lock_guard<std::mutex> g(mu_); return sends_deferred_; }
std::size_t ServerSync::outbox_bytes() const { std::lock_guard<std::mutex> g(mu_); return outbox_bytes_; }
std::uint64_t ServerSync::links_dropped() const { std::lock_guard<std::mutex> g(mu_); return links_dropped_; }
std::uint64_t ServerSync::executed_cmds() const { std::lock_guard<std::mutex> g(mu_); return executed_cmds_; }
std::uint64_t ServerSync::deduped_cmds() const { std::lock_guard<std::mutex> g(mu_); return deduped_cmds_; }
std::uint64_t ServerSync::snapshots_sent() const { std::lock_guard<std::mutex> g(mu_); return snapshots_sent_; }
std::uint64_t ServerSync::deltas_sent() const { std::lock_guard<std::mutex> g(mu_); return deltas_sent_; }

}  // namespace nexus::app::sync
