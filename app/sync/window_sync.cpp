#include "transcript_log.h"
#include "wire.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <random>

namespace nexus::app::sync {
namespace {

constexpr std::size_t kRxScratchBytes = 64u * 1024u;

store::SchemaVersion read_schema(store::Reader& r) {
    std::uint16_t mj = r.u16();
    std::uint16_t mn = r.u16();
    std::uint16_t mrm = r.u16();
    return store::SchemaVersion{mj, mn, mrm};
}

}  // namespace

namespace {

struct SpanReader {
    const std::uint8_t* p = nullptr;
    std::size_t rem = 0;
    bool ok = true;

    explicit SpanReader(store::ByteSpan sp) noexcept : p(sp.data()), rem(sp.size()) {}

    std::uint8_t u8() noexcept {
        if (rem < 1) { ok = false; return 0; }
        std::uint8_t v = *p++;
        --rem;
        return v;
    }
    std::uint16_t u16() noexcept {
        if (rem < 2) { ok = false; return 0; }
        std::uint16_t v = static_cast<std::uint16_t>(static_cast<unsigned>(p[0]) | (static_cast<unsigned>(p[1]) << 8));
        p += 2;
        rem -= 2;
        return v;
    }
    std::uint32_t u32() noexcept {
        if (rem < 4) { ok = false; return 0; }
        std::uint32_t v = store::get_u32(p);
        p += 4;
        rem -= 4;
        return v;
    }
    std::uint64_t u64() noexcept {
        if (rem < 8) { ok = false; return 0; }
        std::uint64_t lo = store::get_u32(p);
        std::uint64_t hi = store::get_u32(p + 4);
        p += 8;
        rem -= 8;
        return lo | (hi << 32);
    }
    std::string_view sv() noexcept {
        const std::uint32_t n = u32();
        if (!ok || rem < n) { ok = false; return {}; }
        std::string_view out(reinterpret_cast<const char*>(p), n);
        p += n;
        rem -= n;
        return out;
    }
    store::ByteSpan span() noexcept {
        const std::uint32_t n = u32();
        if (!ok || rem < n) { ok = false; return {}; }
        store::ByteSpan out(p, n);
        p += n;
        rem -= n;
        return out;
    }
};

const std::string& ch_state_str() {
    static const std::string s(kChannelState);
    return s;
}
const std::string& ch_cmd_str() {
    static const std::string s(kChannelCmd);
    return s;
}
const std::string& ch_blob_str() {
    static const std::string s(kChannelBlob);
    return s;
}

}  // namespace

void WindowSync::init_scratch_unlocked() {
    rx_frames_[ch_state_str()].reserve(8192);
    rx_frames_[ch_cmd_str()].reserve(4096);
    rx_frames_[ch_blob_str()].reserve(8192);
    rx_body_scratch_.reserve(4096);
    lookup_scratch_.kind.reserve(64);
    lookup_scratch_.key.reserve(64);
}

namespace {

std::uint64_t next_window_epoch() {
    static std::atomic<std::uint64_t> counter{1};
    std::uint64_t seq = counter.fetch_add(1, std::memory_order_relaxed);
    std::random_device rd;
    std::uint64_t hi = (static_cast<std::uint64_t>(rd()) << 32) ^ static_cast<std::uint64_t>(rd());
    std::uint64_t ep = (hi & ~std::uint64_t{0xFFFFULL}) | (seq & 0xFFFFULL);
    return ep == 0 ? 1ULL : ep;
}

}  // namespace

WindowSync::WindowSync(ChannelTransport& transport, WindowOptions opts)
    : transport_(transport), opts_(std::move(opts)),
      client_epoch_(opts_.client_epoch != 0 ? opts_.client_epoch : next_window_epoch()) {
    if (opts_.client_id.empty()) {
        // A unique id per WindowSync: windows never share a dedup lineage on the server. Whoever says it is this window
        // (ServerOptions::claim), so it is 128 random bits of the system's and nothing of the epoch is in it. The window
        // engine names its own (UnifiedWindowEngine::open); this is for a WindowSync with no engine.
        std::random_device system;      // throws when the system has none to give
        char buf[48];
        std::snprintf(buf, sizeof(buf), "window-%08x%08x%08x%08x", system(), system(), system(), system());
        opts_.client_id = buf;
    }
    init_scratch_unlocked();
}

std::string WindowSync::client_id() const {
    std::lock_guard<std::mutex> g(mu_);
    return opts_.client_id;
}

std::uint64_t WindowSync::acked_command_watermark() const {
    std::lock_guard<std::mutex> g(mu_);
    return acked_cmd_watermark_unlocked();
}

std::uint64_t WindowSync::client_epoch() const {
    std::lock_guard<std::mutex> g(mu_);
    return client_epoch_;
}

void WindowSync::observe(SyncStep step, std::uint64_t seq, std::uint64_t cmd_seq, std::size_t count) {
    if (opts_.observer) opts_.observer->on_step({step, seq, cmd_seq, count});
}

void WindowSync::set_transcript_view(TranscriptView view) {
    std::lock_guard<std::mutex> g(mu_);
    if (opts_.view == view) return;
    opts_.view = view;
    needs_hello_ = true;
    force_snapshot_on_hello_ = true;
}

Status WindowSync::send_hello(bool force_resync) {
    std::lock_guard<std::mutex> g(mu_);
    if (opts_.client_id.empty()) return Status::make(Code::Refused, "empty client_id");
    return send_hello_unlocked(force_resync);
}

std::uint64_t WindowSync::acked_cmd_watermark_unlocked() const {
    // Every seq at or below the watermark has had its outcome delivered, so this window never
    // sends it again. Commands still pending (sent or not) are above it, so a server without a
    // durable record for this epoch can adopt it and still run every pending command.
    std::uint64_t lowest_pending = next_cmd_seq_ + 1;
    for (const auto& p : pending_cmds_) lowest_pending = std::min(lowest_pending, p.cmd_seq);
    return lowest_pending - 1;
}

// The one WindowHello encoder: send_hello() and tick()'s reconnect hello both come here, so the
// acked watermark and this instance's client_epoch are on every hello. A lineage restored from a
// wire-1 handover has no epoch (0) and keeps the wire-1 hello: next_cmd_seq, no epoch, which the
// server does not take as a watermark.
Status WindowSync::send_hello_unlocked(bool force_resync) {
    force_resync = force_resync || force_snapshot_on_hello_;
    store::Writer w;
    w.str(opts_.client_id);
    w.u64(applied_seq_);
    const auto acked = acked_cmd_watermark_unlocked();
    const auto watermark = opts_.durable_commands ? std::min(acked, checkpointed_commands_.acked_through) : acked;
    w.u64(client_epoch_ != 0 ? watermark : next_cmd_seq_);
    w.u8(force_resync ? 1 : 0);
    const auto view = static_cast<std::uint8_t>(static_cast<std::uint8_t>(opts_.view) |
                                                (opts_.history_on_request ? kHelloTailBit : 0u));
    if (client_epoch_ != 0 || view != 0) w.u64(client_epoch_);
    if (view != 0) w.u8(view);
    store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::WindowHello, w.out());
    Status s = transport_.send(kChannelState, frame.data(), frame.size());
    if (s.is_ok()) {
        needs_hello_ = false;
        version_told_ = false;
        force_snapshot_on_hello_ = false;
        reported_watermark_ = watermark;
        observe(SyncStep::SendHello, applied_seq_, next_cmd_seq_, force_resync ? 1 : 0);
    }
    return s;
}

// Tell the server the watermark moved, so it can count this epoch's record drained (and trim it)
// without waiting for a reconnect. Sent from tick() after acks land; never before the hello, and
// only to a server whose frames on this link said it speaks wire 2 (a wire-1 server does not know
// message 13 and would drop its whole read buffer at it).
Status WindowSync::send_watermark_unlocked() {
    const auto acked = acked_cmd_watermark_unlocked();
    const auto wm = opts_.durable_commands ? std::min(acked, checkpointed_commands_.acked_through) : acked;
    if (needs_hello_ || client_epoch_ == 0 || server_major_ < 2 || wm <= reported_watermark_) return Status::ok();
    store::Writer w;
    w.str(opts_.client_id);
    w.u64(client_epoch_);
    w.u64(wm);
    store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::CommandWatermark, w.out());
    Status s = transport_.send(kChannelCmd, frame.data(), frame.size());
    if (s.is_ok()) reported_watermark_ = wm;
    return s;
}

// Which build this window is. A server that does not know the message would drop what it has read, so it goes only once
// the server's frames have said its wire. One the link refuses goes at the next tick.
void WindowSync::send_app_version_unlocked() {
    const bool takes_it = server_major_ > kWireMajor ||
                          (server_major_ == kWireMajor && server_minor_ >= kWireMinorWindowVersion);
    if (needs_hello_ || refused_ || version_told_ || !takes_it || opts_.app_version.empty()) return;
    store::Writer w;
    w.str(opts_.client_id);
    w.str(opts_.app_version);
    const store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::WindowVersion, w.out());
    version_told_ = transport_.send(ch_state_str(), frame.data(), frame.size()).is_ok();
}

Status WindowSync::send_resync_unlocked() {
    store::Writer wr;
    wr.str(opts_.client_id);
    wr.u64(applied_seq_);
    store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::ResyncRequest, wr.out());
    Status s = transport_.send(ch_state_str(), frame.data(), frame.size());
    if (s.is_ok()) resync_due_ = false;
    return s;
}

void WindowSync::on_link_reconnected() {
    std::lock_guard<std::mutex> g(mu_);
    // The replacement byte streams start at frame boundaries. A partial ack
    // from the old link would corrupt the ack replayed on the new link.
    for (auto& [channel, frames] : rx_frames_) {
        (void)channel;
        frames.clear();
    }
    staging_ = StagingSnapshot{};
    staging_blobs_.clear();
    needs_hello_ = true;
    catching_up_unlocked();
    heard_ask_due_ = false;
    resync_due_ = false;  // The new hello already requests catch-up from applied_seq_.
    server_major_ = 0;   // a new link may reach another server build
    server_minor_ = 0;
    refused_ = false;
    history_asked_.clear();  // an answer on the old link is not coming: asked again on this one
    for (auto& cmd : pending_cmds_) cmd.sent = false;
    resend_probe_ = !pending_cmds_.empty();

    // An upload is not resent on a new link: the server forgot it with the old one. It has failed.
    for (const auto& up : uploads_out_) upload_answers_[up.id] = UploadAnswer{false, "link-lost"};
    uploads_out_.clear();
    // Nor is a blob's answer: one the server sent while the link was gone is lost. Whoever wants it asks again.
    for (const auto& id : blob_asks_) blob_refusals_[id] = "link-lost";
    blob_asks_.clear();
}

Status WindowSync::send_upload(const std::string& session, const std::string& name, store::Bytes bytes,
                               std::uint64_t* out_upload_id) {
    if (session.empty() || session.size() > kMaxUploadSessionBytes || name.empty() ||
        name.size() > kMaxUploadNameBytes) {
        return Status::make(Code::Refused, "invalid upload session or name");
    }
    std::lock_guard<std::mutex> g(mu_);
    const std::uint64_t id = ++next_upload_id_;
    if (out_upload_id) *out_upload_id = id;
    if (bytes.size() > kMaxUploadBytes) {
        upload_answers_[id] = UploadAnswer{false, "too-large"};
        return Status::ok();
    }
    uploads_out_.push_back(UploadOut{id, session, name, std::move(bytes), 0, false});
    (void)flush_uploads_unlocked();
    return Status::ok();
}

Status WindowSync::flush_uploads_unlocked() {
    // Only to a server whose frames on this link said its version: before that, uploads wait.
    if (needs_hello_ || refused_ || server_major_ == 0) return Status::ok();
    const bool takes_uploads = server_major_ > kWireMajor ||
                               (server_major_ == kWireMajor && server_minor_ >= kWireMinorUploads);
    if (!takes_uploads) {
        for (const auto& up : uploads_out_) upload_answers_[up.id] = UploadAnswer{false, "server-too-old"};
        uploads_out_.clear();
        return Status::ok();
    }
    // One file's bytes at a time, in the order given (ServerOptions::max_arriving_bytes): the next begins once the last of
    // the one before it is on its way, and does not wait for where it was put.
    for (auto& up : uploads_out_) {
        const bool last = up.bytes.size() - up.acked <= kUploadChunkBytes;
        if (up.in_flight) {
            if (last) continue;
            return Status::ok();
        }
        const std::size_t len = std::min<std::size_t>(kUploadChunkBytes, up.bytes.size() - up.acked);
        store::Writer w;
        w.u64(up.id);
        w.str(up.session);
        w.str(up.name);
        w.u64(up.bytes.size());
        w.u64(up.acked);
        w.bytes(store::ByteSpan(up.bytes.data() + up.acked, len));
        store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::UploadChunk, w.out());
        Status s = transport_.send(kChannelBlob, frame.data(), frame.size());
        if (!s.is_ok()) return s;  // the link refused it: sent again next tick
        up.in_flight = true;
        if (!last) return Status::ok();
    }
    return Status::ok();
}

Status WindowSync::handle_upload_answer(store::ByteSpan body) {
    store::Reader r(body);
    const std::uint64_t id = r.u64();
    const std::uint8_t state = r.u8();
    const std::uint64_t received = r.u64();
    std::string text = r.str();
    if (!r.ok() || !r.done() || id == 0 || state > wire::kUploadRefused ||
        (state != wire::kUploadMore && text.empty())) {
        return Status::make(Code::Failed, "malformed UploadAnswer");
    }
    auto it = std::find_if(uploads_out_.begin(), uploads_out_.end(), [&](const UploadOut& u) { return u.id == id; });
    if (it == uploads_out_.end() || !it->in_flight) return Status::ok();  // not ours on this link, or unasked
    if (state == wire::kUploadMore) {
        const std::uint64_t sent_end = it->acked + std::min<std::size_t>(kUploadChunkBytes, it->bytes.size() - it->acked);
        if (received != sent_end || received >= it->bytes.size()) {
            upload_answers_[id] = UploadAnswer{false, "malformed-upload"};
            uploads_out_.erase(it);
            return Status::ok();
        }
        it->acked = received;
        it->in_flight = false;
        return Status::ok();
    }
    upload_answers_[id] = UploadAnswer{state == wire::kUploadPlaced, std::move(text)};
    uploads_out_.erase(it);
    return Status::ok();
}

std::optional<WindowSync::UploadAnswer> WindowSync::upload_answer(std::uint64_t upload_id) const {
    std::lock_guard<std::mutex> g(mu_);
    auto it = upload_answers_.find(upload_id);
    return it == upload_answers_.end() ? std::nullopt : std::optional<UploadAnswer>(it->second);
}

std::optional<WindowSync::UploadAnswer> WindowSync::take_upload_answer(std::uint64_t upload_id) {
    std::lock_guard<std::mutex> g(mu_);
    auto it = upload_answers_.find(upload_id);
    if (it == upload_answers_.end()) return std::nullopt;
    UploadAnswer answer = std::move(it->second);
    upload_answers_.erase(it);
    return answer;
}

std::size_t WindowSync::uploads_unanswered() const {
    std::lock_guard<std::mutex> g(mu_);
    return uploads_out_.size();
}

std::uint64_t WindowSync::upload_acked_bytes(std::uint64_t upload_id) const {
    std::lock_guard<std::mutex> g(mu_);
    for (const auto& up : uploads_out_) {
        if (up.id == upload_id) return up.acked;
    }
    return 0;
}

Status WindowSync::send_command(const std::string& name, store::ByteSpan payload, std::uint64_t* out_cmd_seq) {
    if (name.empty()) return Status::make(Code::Refused, "empty command name");
    std::lock_guard<std::mutex> g(mu_);
    std::uint64_t seq = ++next_cmd_seq_;
    pending_cmds_.push_back(PendingCmd{seq, name, store::Bytes(payload.begin(), payload.end()), false, false});
    if (out_cmd_seq) *out_cmd_seq = seq;
    observe(SyncStep::SendCmd, applied_seq_, seq, payload.size());
    // Queued: a send the link refuses now goes out on a later tick(), so this is not an error.
    (void)flush_pending_commands();
    return Status::ok();
}

Status WindowSync::flush_pending_commands() {
    // Nothing goes out ahead of the hello: the hello carries the watermark the server judges
    // these seqs against. They wait, unsent, for tick() to send the hello first. Nothing goes to a
    // server that refused this window either; they stay pending for the next link.
    if (needs_hello_ || refused_) return Status::ok();
    for (auto& cmd : pending_cmds_) {
        // On a new link the lowest pending command goes alone, and the rest once an ack has come. The
        // server may hold more unreported acks than its bound (ServerOptions::max_unreported_ack_bytes),
        // and drops the link at the first new command it then reads. Sent all at once, the resent
        // commands' answers and that drop would go together, on every link, for good. The hello reports
        // every command below the lowest, so the lowest is always answered and each link moves the
        // watermark (models/AppSyncCmdHalf.tla WindowFlush). With durable_commands the hello reports only
        // what the checkpoint has saved: a link may then still drop unanswered, until the checkpoint,
        // which the window goes on writing whatever the link does, has caught up.
        if (resend_probe_ && &cmd != &pending_cmds_.front()) break;
        if (opts_.durable_commands && cmd.cmd_seq > checkpointed_commands_.last_sequence &&
            !(leaving_checkpoint_ && cmd.ever_sent)) break;
        if (cmd.sent) continue;
        store::Writer w;
        w.str(opts_.client_id);
        w.u64(cmd.cmd_seq);
        w.str(cmd.name);
        w.bytes(cmd.payload);
        if (client_epoch_ != 0) w.u64(client_epoch_);
        store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::Command, w.out());
        Status s = transport_.send(kChannelCmd, frame.data(), frame.size());
        if (!s.is_ok()) return s;
        cmd.sent = cmd.ever_sent = true;
    }
    return Status::ok();
}

Status WindowSync::request_blob(const std::string& blob_id) {
    if (blob_id.empty()) return Status::make(Code::Refused, "empty blob_id");
    {
        std::lock_guard<std::mutex> g(mu_);
        blob_refusals_.erase(blob_id);  // asked again: the old answer is no longer the answer
        blob_asks_.insert(blob_id);
    }
    store::Writer w;
    w.str(blob_id);
    store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::BlobRequest, w.out());
    const Status sent = transport_.send(kChannelBlob, frame.data(), frame.size());
    if (!sent.is_ok()) {
        std::lock_guard<std::mutex> g(mu_);
        blob_asks_.erase(blob_id);
    }
    return sent;
}



namespace {
constexpr std::string_view kHeardBlob = "nexus-heard?";
}

std::uint64_t WindowSync::arrivals() const {
    std::lock_guard<std::mutex> g(mu_);
    return arrivals_;
}

void WindowSync::ask_heard() {
    std::lock_guard<std::mutex> g(mu_);
    heard_ask_due_ = true;
    send_heard_ask_unlocked();
}

void WindowSync::send_heard_ask_unlocked() {
    if (!heard_ask_due_) return;
    store::Writer w;
    w.str(std::string(kHeardBlob));
    const store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::BlobRequest, w.out());
    if (transport_.send(kChannelBlob, frame.data(), frame.size()).is_ok()) heard_ask_due_ = false;
}

Status WindowSync::handle_server_hello(store::ByteSpan body) {
    store::Reader r(body);
    bool resumed = r.u8() != 0;
    std::uint64_t srv_seq = r.u64();
    std::uint64_t floor = r.u64();
    (void)floor;
    if (!r.ok() || !r.done()) return Status::make(Code::Failed, "malformed ServerHello");
    if (resumed && srv_seq == applied_seq_) ready_ = true;
    catch_up_to_ = srv_seq;
    if (resumed) caught_up_unlocked();
    return Status::ok();
}

Status WindowSync::handle_snapshot_begin(store::ByteSpan body) {
    store::Reader r(body);
    std::uint64_t seq = r.u64();
    std::uint32_t expected_chunks = r.u32();
    std::uint32_t kcount = r.u32();
    StagingSnapshot st;
    st.active = true;
    st.snapshot_seq = seq;
    st.expected_chunks = expected_chunks;
    for (std::uint32_t i = 0; i < kcount && r.ok(); ++i) {
        std::string k = r.str();
        st.kinds.emplace(std::move(k), read_schema(r));
    }
    if (!r.ok() || !r.done()) return Status::make(Code::Failed, "malformed SnapshotBegin");
    staging_ = std::move(st);
    return Status::ok();
}

Status WindowSync::handle_snapshot_chunk(store::ByteSpan body) {
    if (!staging_.active) return Status::make(Code::Refused, "SnapshotChunk without active SnapshotBegin");
    store::Reader r(body);
    std::uint64_t seq = r.u64();
    std::uint32_t chunk_idx = r.u32();
    std::uint32_t rcount = r.u32();
    if (!r.ok() || seq != staging_.snapshot_seq || chunk_idx != staging_.got_chunks) {
        return Status::make(Code::OutOfOrder, "SnapshotChunk seq or index mismatch");
    }
    // Each record encodes at least kind(4) + key(4) + version(8) + schema(6) + value(4) = 26 bytes.
    if (rcount > r.remaining() / 26u) {
        return Status::make(Code::Failed, "malformed SnapshotChunk");
    }
    std::vector<store::Record> parsed;
    parsed.reserve(rcount);
    for (std::uint32_t i = 0; i < rcount && r.ok(); ++i) {
        store::Record rec;
        rec.kind = r.str();
        rec.key = r.str();
        rec.version = r.u64();
        rec.schema = read_schema(r);
        rec.value = r.bytes();
        parsed.push_back(std::move(rec));
    }
    if (!r.ok() || !r.done()) return Status::make(Code::Failed, "malformed SnapshotChunk");
    for (auto& rec : parsed) {
        staging_.kinds[rec.kind] = rec.schema;
        staging_.records[store::RecordKey{rec.kind, rec.key}] = std::move(rec);
    }
    ++staging_.got_chunks;
    return Status::ok();
}

Status WindowSync::handle_snapshot_end(store::ByteSpan body) {
    if (!staging_.active) return Status::make(Code::Refused, "SnapshotEnd without active SnapshotBegin");
    store::Reader r(body);
    std::uint64_t seq = r.u64();
    std::uint32_t total_recs = r.u32();
    if (!r.ok() || !r.done() || seq != staging_.snapshot_seq ||
        staging_.got_chunks != staging_.expected_chunks || staging_.records.size() != total_recs) {
        staging_ = StagingSnapshot{};
        return Status::make(Code::Failed, "incomplete snapshot rejected cleanly");
    }
    records_ = std::move(staging_.records);
    kinds_ = std::move(staging_.kinds);
    applied_seq_ = staging_.snapshot_seq;
    history_first_ = std::move(staging_.history_first);
    ready_ = true;
    ++snapshots_applied_;
    ++uncounted_arrivals_;      // one for another view (hide mode) has other rows at the same sequence
    catch_up_mark_ = (catch_up_mark_ | 1u) + 1u;    // whatever it brought was there before

    std::vector<store::WatchEvent> events;
    events.reserve(records_.size());
    for (const auto& [rk, rec] : records_) {
        (void)rk;
        events.push_back(store::WatchEvent{applied_seq_, store::HistoryOp::Put, rec.kind, rec.key, rec.version,
                                           rec.schema, rec.value});
    }
    staging_ = StagingSnapshot{};
    observe(SyncStep::ApplySnapshot, applied_seq_, 0, events.size());
    if (!events.empty() && !watchers_.empty()) queued_watches_.push_back({applied_seq_, std::move(events)});
    return Status::ok();
}

Status WindowSync::handle_history_floors(store::ByteSpan body) {
    if (!staging_.active) return Status::make(Code::Refused, "HistoryFloors without active SnapshotBegin");
    store::Reader r(body);
    const std::uint32_t count = r.u32();
    if (!r.ok() || count > r.remaining() / 16u) return Status::make(Code::Failed, "malformed HistoryFloors");
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint64_t sid = r.u64();
        const std::uint64_t first = r.u64();
        if (sid == 0 || first < 2) return Status::make(Code::Failed, "malformed HistoryFloors");
        staging_.history_first[sid] = first;
    }
    return r.done() ? Status::ok() : Status::make(Code::Failed, "malformed HistoryFloors");
}

void WindowSync::want_history(std::uint64_t session_id) {
    std::lock_guard<std::mutex> g(mu_);
    history_wanted_.insert(session_id);
}

std::uint64_t WindowSync::history_first(std::uint64_t session_id) const {
    std::lock_guard<std::mutex> g(mu_);
    const auto it = history_first_.find(session_id);
    return it == history_first_.end() ? 1 : it->second;
}

void WindowSync::ask_history_unlocked() {
    if (needs_hello_ || refused_ || !ready_ || history_first_.empty()) return;
    for (const auto& [sid, first] : history_first_) {
        if (history_wanted_.count(sid) == 0 || history_asked_.count(sid) != 0) continue;
        store::Writer w;
        w.str(opts_.client_id);
        w.u64(sid);
        w.u64(first);
        const store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::HistoryRequest, w.out());
        if (!transport_.send(ch_state_str(), frame.data(), frame.size()).is_ok()) return;  // again next tick
        history_asked_[sid] = first;
    }
}

Status WindowSync::handle_history_page(store::ByteSpan body) {
    store::Reader r(body);
    const std::uint64_t seq = r.u64();
    const std::uint64_t sid = r.u64();
    const std::uint64_t before = r.u64();
    const std::uint64_t first = r.u64();
    const std::uint32_t count = r.u32();
    if (!r.ok() || sid == 0 || first == 0 || first > before || count > before - first || count > r.remaining() / 22u)
        return Status::make(Code::Failed, "malformed HistoryPage");
    std::vector<store::Record> page;
    page.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        store::Record rec;
        rec.kind = kKindSessionTranscriptEntry;
        rec.key = r.str();
        rec.version = r.u64();
        rec.schema = read_schema(r);
        rec.value = r.bytes();
        std::uint64_t of = 0, at = 0;
        if (!r.ok() || !parse_transcript_entry_key(rec.key, of, at) || of != sid || at < first || at >= before)
            return Status::make(Code::Failed, "malformed HistoryPage");
        page.push_back(std::move(rec));
    }
    if (!r.done()) return Status::make(Code::Failed, "malformed HistoryPage");
    const auto asked = history_asked_.find(sid);
    if (asked != history_asked_.end() && asked->second == before) history_asked_.erase(asked);
    // A page for a place this window no longer starts at (a snapshot or a shorter transcript came between): the next
    // ask is from where it starts now. Nor one of another moment than the window's.
    const auto held = history_first_.find(sid);
    if (held == history_first_.end() || held->second != before || seq != applied_seq_) return Status::ok();
    if (first == before) {
        // The server has none: a store read in mid-change, or a transcript gone. Nothing more to ask for here.
        history_first_.erase(held);
        return Status::ok();
    }
    std::vector<store::WatchEvent> events;
    for (auto& rec : page) {
        if (!watchers_.empty())
            events.push_back(store::WatchEvent{applied_seq_, store::HistoryOp::Put, rec.kind, rec.key, rec.version,
                                               rec.schema, rec.value});
        store::RecordKey key{rec.kind, rec.key};
        records_[std::move(key)] = std::move(rec);
    }
    if (first == 1) history_first_.erase(held);
    else held->second = first;
    ++uncounted_arrivals_;
    if (!events.empty()) queued_watches_.push_back({applied_seq_, std::move(events)});
    return Status::ok();
}

// Whether a put is of an entry before the window's first: the server's still, and asked for when wanted.
bool WindowSync::below_history_unlocked(std::string_view kind, std::string_view key) const {
    if (history_first_.empty() || kind != kKindSessionTranscriptEntry) return false;
    std::uint64_t sid = 0, seq = 0;
    if (!parse_transcript_entry_key(key, sid, seq)) return false;
    const auto it = history_first_.find(sid);
    return it != history_first_.end() && seq < it->second;
}

// A transcript that became shorter than where this window starts (a cleared conversation): it holds none of what is
// there now, so it starts just past the end, takes what is added from there, and asks for the rest at once.
void WindowSync::note_transcript_length_unlocked(std::string_view key, const std::uint8_t* value, std::size_t size) {
    if (history_first_.empty()) return;
    std::uint64_t sid = 0;
    const auto parsed = std::from_chars(key.data(), key.data() + key.size(), sid);
    if (parsed.ec != std::errc{} || parsed.ptr != key.data() + key.size()) return;
    const auto it = history_first_.find(sid);
    if (it == history_first_.end()) return;
    const auto length = value == nullptr ? std::optional<std::uint64_t>(0)
                                         : transcript_head_sealed_count(store::ByteSpan(value, size));
    if (!length || *length + 1 >= it->second) return;
    history_asked_.erase(sid);
    if (*length == 0) {
        history_first_.erase(it);
        return;
    }
    it->second = *length + 1;
    history_wanted_.insert(sid);
}

Status WindowSync::handle_delta_batch(store::ByteSpan body) {
    SpanReader vr(body);
    const std::uint64_t prev_seq = vr.u64();
    const std::uint64_t tx_seq = vr.u64();
    const std::uint32_t ev_count = vr.u32();
    // Each event encodes at least op(1) + kind_len(4) + key_len(4) = 9 bytes.
    if (!vr.ok || ev_count > vr.rem / 9u) {
        return Status::make(Code::Failed, "malformed DeltaBatch count");
    }
    for (std::uint32_t i = 0; i < ev_count && vr.ok; ++i) {
        const std::uint8_t raw_op = vr.u8();
        (void)vr.sv();
        (void)vr.sv();
        if (raw_op == static_cast<std::uint8_t>(store::HistoryOp::Put)) {
            (void)vr.u64();
            (void)vr.u16();
            (void)vr.u16();
            (void)vr.u16();
            (void)vr.span();
        } else if (raw_op != static_cast<std::uint8_t>(store::HistoryOp::Erase)) {
            return Status::make(Code::Failed, "bad delta history op");
        }
    }
    if (!vr.ok || vr.rem != 0) return Status::make(Code::Failed, "malformed DeltaBatch");

    if (tx_seq <= applied_seq_) return Status::ok();
    if (prev_seq != applied_seq_ || tx_seq <= prev_seq) {
        ++out_of_order_refusals_;
        observe(SyncStep::RefuseOutOfOrder, tx_seq, 0, 1);
        resync_due_ = true;
        (void)send_resync_unlocked();  // refused by the link: tick() sends it again
        return Status::make(Code::OutOfOrder, "out-of-order delta seq refused");
    }

    const bool need_watch = !watchers_.empty() && ev_count > 0;
    std::vector<store::WatchEvent> events;
    if (need_watch) events.reserve(ev_count);
    std::vector<std::pair<std::string_view, store::ByteSpan>> shorter;  // transcript heads of the batch

    SpanReader ar(body);
    (void)ar.u64();
    (void)ar.u64();
    (void)ar.u32();
    for (std::uint32_t i = 0; i < ev_count; ++i) {
        const auto op = static_cast<store::HistoryOp>(ar.u8());
        const std::string_view kind_sv = ar.sv();
        const std::string_view key_sv = ar.sv();
        lookup_scratch_.kind.assign(kind_sv.data(), kind_sv.size());
        lookup_scratch_.key.assign(key_sv.data(), key_sv.size());
        if (op == store::HistoryOp::Put) {
            const std::uint64_t ver = ar.u64();
            const std::uint16_t mj = ar.u16();
            const std::uint16_t mn = ar.u16();
            const std::uint16_t mrm = ar.u16();
            const store::SchemaVersion sv{mj, mn, mrm};
            const store::ByteSpan val_sp = ar.span();
            if (below_history_unlocked(kind_sv, key_sv)) continue;
            if (!history_first_.empty() && kind_sv == kKindSessionTranscript) shorter.emplace_back(key_sv, val_sp);

            if (kind_sv == kKindSessionTranscriptEntry) note_entry_changed_unlocked(key_sv);
            auto kit = kinds_.find(lookup_scratch_.kind);
            if (kit != kinds_.end()) kit->second = sv;
            else kinds_.emplace(lookup_scratch_.kind, sv);

            auto rit = records_.find(lookup_scratch_);
            if (rit != records_.end()) {
                rit->second.version = ver;
                rit->second.schema = sv;
                rit->second.value.assign(val_sp.begin(), val_sp.end());
            } else {
                store::Record rec;
                rec.kind = lookup_scratch_.kind;
                rec.key = lookup_scratch_.key;
                rec.version = ver;
                rec.schema = sv;
                rec.value.reserve(std::max<std::size_t>(256u, val_sp.size()));
                rec.value.assign(val_sp.begin(), val_sp.end());
                records_.emplace(lookup_scratch_, std::move(rec));
            }
            if (need_watch) {
                events.push_back(store::WatchEvent{
                    tx_seq, op, lookup_scratch_.kind, lookup_scratch_.key, ver, sv,
                    store::Bytes(val_sp.begin(), val_sp.end())});
            }
        } else {
            if (!history_first_.empty() && kind_sv == kKindSessionTranscript) shorter.emplace_back(key_sv, store::ByteSpan());
            if (kind_sv == kKindSessionTranscriptEntry) note_entry_changed_unlocked(key_sv);
            records_.erase(lookup_scratch_);
            if (need_watch) {
                events.push_back(store::WatchEvent{tx_seq, op, lookup_scratch_.kind, lookup_scratch_.key, 0, {}, {}});
            }
        }
    }
    // After the whole batch: an entry it put is judged by where the window started before it.
    for (const auto& [key, value] : shorter) note_transcript_length_unlocked(key, value.data(), value.size());
    applied_seq_ = tx_seq;
    ready_ = true;
    caught_up_unlocked();
    ++deltas_applied_;
    observe(SyncStep::ApplyDelta, applied_seq_, 0, ev_count);
    if (need_watch) queued_watches_.push_back({tx_seq, std::move(events)});
    return Status::ok();
}

Status WindowSync::handle_command_ack(store::ByteSpan body) {
    store::Reader r(body);
    std::string client_id = r.str();
    std::uint64_t cmd_seq = r.u64();
    bool accepted = r.u8() != 0;
    std::uint32_t code = r.u32();
    store::Bytes payload = r.bytes();
    std::uint64_t ack_epoch = 0;
    if (r.ok() && !r.done()) ack_epoch = r.u64();
    if (!r.ok() || !r.done() || client_id != opts_.client_id) return Status::make(Code::Refused, "bad CommandAck");
    if (ack_epoch != 0 && ack_epoch != client_epoch_) return Status::ok();
    resend_probe_ = false;

    auto it = std::find_if(pending_cmds_.begin(), pending_cmds_.end(),
                           [cmd_seq](const PendingCmd& p) { return p.cmd_seq == cmd_seq; });
    if (it != pending_cmds_.end()) {
        pending_cmds_.erase(it);
        completed_cmds_.push_back(CommandResult{cmd_seq, accepted, code, std::move(payload)});
    }
    return Status::ok();
}

Status WindowSync::handle_blob_chunk(store::ByteSpan body) {
    store::Reader r(body);
    std::string blob_id = r.str();
    std::uint64_t total_size = r.u64();
    std::uint32_t crc = r.u32();
    std::uint64_t offset = r.u64();
    store::Bytes data = r.bytes();
    if (!r.ok() || !r.done() || blob_id.empty() || total_size > kMaxFrameBytes) {
        return Status::make(Code::Failed, "malformed BlobChunk");
    }

    auto& sb = staging_blobs_[blob_id];
    if (offset == 0) {
        sb.active = true;
        sb.total_size = total_size;
        sb.crc = crc;
        sb.bytes.clear();
    }
    if (!sb.active || sb.total_size != total_size || sb.crc != crc || offset != sb.bytes.size() ||
        data.size() > sb.total_size - offset) {
        staging_blobs_.erase(blob_id);
        return Status::make(Code::OutOfOrder, "blob chunk offset mismatch");
    }
    sb.bytes.insert(sb.bytes.end(), data.begin(), data.end());
    if (sb.bytes.size() == sb.total_size) {
        if (store::crc32c(sb.bytes) != sb.crc) {
            staging_blobs_.erase(blob_id);
            return Status::make(Code::Failed, "blob CRC mismatch");
        }
        blobs_[blob_id] = std::move(sb.bytes);
        ++uncounted_arrivals_;
        blob_asks_.erase(blob_id);
        staging_blobs_.erase(blob_id);
        blob_refusals_.erase(blob_id);
        observe(SyncStep::SyncBlob, applied_seq_, 0, blobs_[blob_id].size());
    }
    return Status::ok();
}

Status WindowSync::handle_blob_refused(store::ByteSpan body) {
    store::Reader r(body);
    std::string blob_id = r.str();
    std::string reason = r.str();
    if (!r.ok() || !r.done() || blob_id.empty() || reason.empty()) {
        return Status::make(Code::Failed, "malformed BlobRefused");
    }
    if (blob_id == kHeardBlob) return Status::ok();  // the answer to ask_heard: that it came is all of it
    staging_blobs_.erase(blob_id);
    blob_refusals_[blob_id] = std::move(reason);
    ++uncounted_arrivals_;
    blob_asks_.erase(blob_id);
    return Status::ok();
}

Status WindowSync::handle_sync_error(store::ByteSpan body) {
    store::Reader r(body);
    const std::uint32_t raw_code = r.u32();
    std::string msg = r.str();
    if (!r.ok() || !r.done() || raw_code > static_cast<std::uint32_t>(Code::AckEvicted)) {
        return Status::make(Code::Failed, "malformed SyncError");
    }
    Code code = static_cast<Code>(raw_code);
    // What a server of wire 2.0 says of the blob ask_heard asked for: its answer, and no fault of the link.
    if (code == Code::NotFound && msg == "blob not found: " + std::string(kHeardBlob)) return Status::ok();
    last_error_ = Status::make(code, std::move(msg));
    if (code == Code::VersionMismatch) {
        refused_ = true;
        too_old_ = false;   // the two versions go together by their numbers: whatever the server means, asking on is right
        observe(SyncStep::VersionRefused, applied_seq_, 0, 1);
    }
    return last_error_;
}

Status WindowSync::pump_channel(const std::string& ch) {
    std::uint8_t scratch[kRxScratchBytes];
    auto& buf = rx_frames_[ch];
    for (int iter = 0; iter < 64; ++iter) {
        std::size_t got = 0;
        Status rs = transport_.receive(ch, scratch, sizeof(scratch), got);
        if (!rs.is_ok()) return rs;
        if (got == 0) break;
        ++arrivals_;
        buf.insert(buf.end(), scratch, scratch + got);
        if (buf.size() > kMaxFrameBytes + 64u) {
            buf.clear();
            return Status::make(Code::Failed, "window rx buffer exceeded limit");
        }
    }

    for (;;) {
        wire::FrameHeader hdr;
        bool got_frame = false;
        Status ps = wire::pop_frame(buf, hdr, rx_body_scratch_, got_frame);
        if (!ps.is_ok()) { last_error_ = ps; return ps; }
        if (!got_frame) break;
        if (!SyncVersion::compatible(opts_.version, hdr.version)) {
            // One plain line naming the end that is too old. Sticky until a new link: nothing more
            // is sent, and pending commands stay pending.
            observe(SyncStep::VersionRefused, applied_seq_, 0, 1);
            refused_ = true;
            too_old_ = opts_.version.wire_major < hdr.version.min_reader_major;
            buf.clear();
            last_error_ = Status::make(Code::VersionMismatch, version_refusal(opts_.version, hdr.version, false));
            return last_error_;
        }
        if (hdr.version.wire_major > server_major_) {
            server_major_ = hdr.version.wire_major;
            server_minor_ = hdr.version.wire_minor;
        } else if (hdr.version.wire_major == server_major_) {
            server_minor_ = std::max(server_minor_, hdr.version.wire_minor);
        }
        const store::ByteSpan body(rx_body_scratch_);
        Status hs;
        switch (hdr.type) {
            case wire::MsgType::ServerHello: hs = handle_server_hello(body); break;
            case wire::MsgType::SnapshotBegin: hs = handle_snapshot_begin(body); break;
            case wire::MsgType::SnapshotChunk: hs = handle_snapshot_chunk(body); break;
            case wire::MsgType::SnapshotEnd: hs = handle_snapshot_end(body); break;
            case wire::MsgType::DeltaBatch: hs = handle_delta_batch(body); break;
            case wire::MsgType::HistoryFloors: hs = handle_history_floors(body); break;
            case wire::MsgType::HistoryPage: hs = handle_history_page(body); break;
            case wire::MsgType::CommandAck: hs = handle_command_ack(body); break;
            case wire::MsgType::BlobChunk: hs = handle_blob_chunk(body); break;
            case wire::MsgType::BlobRefused: hs = handle_blob_refused(body); break;
            case wire::MsgType::UploadAnswer: hs = handle_upload_answer(body); break;
            case wire::MsgType::SyncError: hs = handle_sync_error(body); break;
            case wire::MsgType::WindowHello:
            case wire::MsgType::Command:
            case wire::MsgType::ResyncRequest:
            case wire::MsgType::BlobRequest:
            case wire::MsgType::CommandWatermark:
            case wire::MsgType::UploadChunk:
            case wire::MsgType::HistoryRequest:
            case wire::MsgType::WindowVersion:
                hs = Status::make(Code::Refused, "unexpected server message type");
                break;
        }
        if (!hs.is_ok()) {
            last_error_ = hs;
            if (hs.code != Code::OutOfOrder) return hs;
        }
    }
    return Status::ok();
}

Status WindowSync::tick() {
    std::vector<PendingWatch> to_dispatch;
    std::vector<Watcher> watchers_copy;
    Status final_status = Status::ok();
    {
        std::lock_guard<std::mutex> g(mu_);
        if (refused_) return last_error_;
        // A send the link refuses (its queue full) is no error: the hello stays due, the commands
        // unsent, the watermark unreported, the resync due, and each goes again next tick. The
        // tick reads on regardless, so a window whose command send is refused still drains what
        // the server sends, and neither direction can hold the other up.
        if (needs_hello_) (void)send_hello_unlocked(false);
        (void)flush_pending_commands();
        if (resync_due_) (void)send_resync_unlocked();
        send_heard_ask_unlocked();
        final_status = pump_channel(ch_state_str());
        if (final_status.is_ok()) final_status = pump_channel(ch_cmd_str());
        if (final_status.is_ok()) final_status = pump_channel(ch_blob_str());
        if (final_status.is_ok()) ask_history_unlocked();
        if (final_status.is_ok()) (void)flush_uploads_unlocked();
        if (final_status.is_ok()) (void)send_watermark_unlocked();
        if (final_status.is_ok()) send_app_version_unlocked();
        if (!queued_watches_.empty()) {
            to_dispatch = std::move(queued_watches_);
            queued_watches_.clear();
            watchers_copy = watchers_;
        }
    }
    for (const auto& pw : to_dispatch) {
        for (const auto& w : watchers_copy) {
            store::WatchBatch batch;
            batch.tx_seq = pw.tx_seq;
            for (const auto& ev : pw.events) {
                if (w.filter.matches(ev)) batch.events.push_back(ev);
            }
            if (!batch.events.empty() && w.cb) w.cb(batch);
        }
    }
    return final_status;
}

CommandCheckpointRange WindowSync::command_checkpoint_range() const {
    std::lock_guard<std::mutex> g(mu_);
    return {next_cmd_seq_, acked_cmd_watermark_unlocked()};
}

void WindowSync::allow_checkpointed_commands(CommandCheckpointRange range) {
    std::lock_guard<std::mutex> g(mu_);
    checkpointed_commands_ = range;
}

bool WindowSync::leave_checkpoint() {
    std::lock_guard<std::mutex> g(mu_);
    if (!opts_.durable_commands) return true;
    leaving_checkpoint_ = std::any_of(pending_cmds_.begin(), pending_cmds_.end(), [this](const auto& c) {
        return c.ever_sent || c.cmd_seq <= checkpointed_commands_.last_sequence;
    });
    if (leaving_checkpoint_) return false;
    opts_.durable_commands = false;
    client_epoch_ = next_window_epoch();
    needs_hello_ = true;   // names the new lineage, and what was answered, before any command of it
    return true;
}

void WindowSync::rejoin_checkpoint() {
    std::lock_guard<std::mutex> g(mu_);
    if (opts_.durable_commands) return;
    opts_.durable_commands = true;
    checkpointed_commands_ = {0, acked_cmd_watermark_unlocked()};
}

Status WindowSync::save_handover(store::Bytes& out, bool include_replica) const {
    std::lock_guard<std::mutex> g(mu_);
    std::vector<SyncCommand> cmds;
    cmds.reserve(pending_cmds_.size());
    for (const auto& p : pending_cmds_) cmds.push_back(SyncCommand{opts_.client_id, p.cmd_seq, p.name, p.payload});
    if (include_replica) {
        out = wire::encode_window_handover(opts_.version, opts_.client_id, applied_seq_, next_cmd_seq_,
                                           kinds_, records_, cmds, blobs_, client_epoch_, history_first_);
    } else {
        out = wire::encode_window_handover(opts_.version, opts_.client_id, 0, next_cmd_seq_,
                                           {}, {}, cmds, {}, client_epoch_);
    }
    if (opts_.observer) opts_.observer->on_step({SyncStep::SaveHandover, applied_seq_, next_cmd_seq_, cmds.size()});
    return Status::ok();
}

Status WindowSync::restore_handover(store::ByteSpan data, bool force_snapshot) {
    SyncVersion ver;
    std::string cid;
    std::uint64_t app_seq = 0, ncmd = 0;
    std::map<std::string, store::SchemaVersion> kmap;
    std::map<store::RecordKey, store::Record> rmap;
    std::vector<SyncCommand> cmds;
    std::map<std::string, store::Bytes> bmap;
    std::uint64_t rest_epoch = 0;
    std::map<std::uint64_t, std::uint64_t> firsts;
    Status ds = wire::decode_window_handover(data, opts_.version, ver, cid, app_seq, ncmd, kmap, rmap, cmds, bmap, &rest_epoch,
                                             &firsts);
    if (!ds.is_ok()) {
        if (ds.code == Code::VersionMismatch) observe(SyncStep::VersionRefused, app_seq, 0, 1);
        return ds;
    }

    if (cid.empty() || ncmd == UINT64_MAX || (opts_.durable_commands && rest_epoch == 0)) {
        return Status::make(Code::Refused, "invalid window command lineage");
    }
    std::uint64_t previous = 0;
    for (const auto& command : cmds) {
        if (command.client_id != cid || command.cmd_seq <= previous || command.cmd_seq > ncmd ||
            command.name.empty()) {
            return Status::make(Code::Refused, "invalid pending window command");
        }
        previous = command.cmd_seq;
    }

    std::lock_guard<std::mutex> g(mu_);
    opts_.client_id = std::move(cid);
    applied_seq_ = app_seq;
    // The lineage goes on: a wire-1 window's handover has no epoch, and its pending seqs were sent
    // without one, so this window keeps epoch 0 and the wire-1 frames, and the server's in-memory
    // session for that client_id answers a resend of a seq that already ran.
    client_epoch_ = rest_epoch;
    server_major_ = 0;
    refused_ = false;
    next_cmd_seq_ = ncmd;
    kinds_ = std::move(kmap);
    records_ = std::move(rmap);
    history_first_ = std::move(firsts);
    history_asked_.clear();
    blobs_ = std::move(bmap);
    pending_cmds_.clear();
    completed_cmds_.clear();
    reported_watermark_ = 0;
    checkpointed_commands_ = {};
    for (auto& cmd : cmds) {
        pending_cmds_.push_back(PendingCmd{cmd.cmd_seq, std::move(cmd.name), std::move(cmd.payload), false, true});
    }
    staging_ = StagingSnapshot{};
    staging_blobs_.clear();
    rx_frames_.clear();
    init_scratch_unlocked();
    queued_watches_.clear();
    needs_hello_ = true;
    resend_probe_ = !pending_cmds_.empty();
    resync_due_ = false;
    force_snapshot_on_hello_ = force_snapshot;
    ready_ = false;
    catching_up_unlocked();
    last_error_ = Status::ok();
    observe(SyncStep::RestoreHandover, applied_seq_, next_cmd_seq_, pending_cmds_.size());
    return Status::ok();
}

std::uint64_t WindowSync::applied_seq() const { std::lock_guard<std::mutex> g(mu_); return applied_seq_; }
std::uint64_t WindowSync::catch_up_mark() const { std::lock_guard<std::mutex> g(mu_); return catch_up_mark_; }
bool WindowSync::ready() const { std::lock_guard<std::mutex> g(mu_); return ready_; }
Status WindowSync::last_error() const { std::lock_guard<std::mutex> g(mu_); return last_error_; }

std::optional<store::Record> WindowSync::get(const std::string& kind, const std::string& key) const {
    std::lock_guard<std::mutex> g(mu_);
    lookup_scratch_.kind.assign(kind.data(), kind.size());
    lookup_scratch_.key.assign(key.data(), key.size());
    auto it = records_.find(lookup_scratch_);
    return it == records_.end() ? std::nullopt : std::optional<store::Record>(it->second);
}

bool WindowSync::read_record_span(std::string_view kind, std::string_view key,
                                  bool (*fn)(store::ByteSpan, void*), void* ctx) const {
    if (fn == nullptr) return false;
    std::lock_guard<std::mutex> g(mu_);
    lookup_scratch_.kind.assign(kind.data(), kind.size());
    lookup_scratch_.key.assign(key.data(), key.size());
    auto it = records_.find(lookup_scratch_);
    if (it == records_.end()) return false;
    return fn(store::ByteSpan(it->second.value), ctx);
}

void WindowSync::note_entry_changed_unlocked(std::string_view key) {
    std::uint64_t session = 0, entry = 0;
    if (!parse_transcript_entry_key(key, session, entry)) return;
    auto& changes = entry_changes_[session];
    while (!changes.lowest.empty() && changes.lowest.back().second >= entry) changes.lowest.pop_back();
    changes.lowest.emplace_back(++entry_change_, entry);
    if (changes.lowest.size() <= kEntryChangesKept) return;
    changes.forgotten = changes.lowest.front().first;
    changes.lowest.pop_front();
}

std::uint64_t WindowSync::lowest_entry_changed(std::uint64_t session_id, std::uint64_t& mark) const {
    std::lock_guard<std::mutex> g(mu_);
    const auto since = std::exchange(mark, entry_change_);
    const auto held = entry_changes_.find(session_id);
    if (held == entry_changes_.end()) return 0;
    if (since < held->second.forgotten) return 1;
    for (const auto& [count, entry] : held->second.lowest)
        if (count > since) return entry;
    return 0;
}

std::uint64_t WindowSync::uncounted_arrivals() const {
    std::lock_guard<std::mutex> g(mu_);
    return uncounted_arrivals_;
}

std::uint64_t WindowSync::record_version(std::string_view kind, std::string_view key) const {
    std::lock_guard<std::mutex> g(mu_);
    lookup_scratch_.kind.assign(kind.data(), kind.size());
    lookup_scratch_.key.assign(key.data(), key.size());
    const auto it = records_.find(lookup_scratch_);
    return it == records_.end() ? 0 : it->second.version;
}

std::vector<store::Record> WindowSync::list(const std::string& kind, const std::string& key_prefix) const {
    std::lock_guard<std::mutex> g(mu_);
    std::vector<store::Record> out;
    for (auto it = records_.lower_bound(store::RecordKey{kind, key_prefix}); it != records_.end(); ++it) {
        if (it->first.kind != kind) break;
        if (!key_prefix.empty() && it->first.key.compare(0, key_prefix.size(), key_prefix) != 0) break;
        out.push_back(it->second);
    }
    return out;
}

std::map<std::string, store::SchemaVersion> WindowSync::kinds() const { std::lock_guard<std::mutex> g(mu_); return kinds_; }

std::optional<std::string> WindowSync::blob_refusal(const std::string& blob_id) const {
    std::lock_guard<std::mutex> g(mu_);
    auto it = blob_refusals_.find(blob_id);
    return it == blob_refusals_.end() ? std::nullopt : std::optional<std::string>(it->second);
}

std::optional<store::Bytes> WindowSync::get_blob(const std::string& blob_id) const {
    std::lock_guard<std::mutex> g(mu_);
    auto it = blobs_.find(blob_id);
    return it == blobs_.end() ? std::nullopt : std::optional<store::Bytes>(it->second);
}

std::optional<store::Bytes> WindowSync::take_blob(const std::string& blob_id) {
    std::lock_guard<std::mutex> g(mu_);
    blob_refusals_.erase(blob_id);
    auto it = blobs_.find(blob_id);
    if (it == blobs_.end()) return std::nullopt;
    std::optional<store::Bytes> bytes(std::move(it->second));
    blobs_.erase(it);
    return bytes;
}

store::WatcherId WindowSync::watch(store::WatchFilter filter, store::WatchCallback cb) {
    std::lock_guard<std::mutex> g(mu_);
    store::WatcherId id = next_watcher_id_++;
    watchers_.push_back(Watcher{id, std::move(filter), std::move(cb)});
    return id;
}

void WindowSync::unwatch(store::WatcherId id) {
    std::lock_guard<std::mutex> g(mu_);
    watchers_.erase(std::remove_if(watchers_.begin(), watchers_.end(),
                                   [id](const Watcher& w) { return w.id == id; }),
                    watchers_.end());
}

std::optional<CommandResult> WindowSync::take_command_result(std::uint64_t cmd_seq) {
    std::lock_guard<std::mutex> g(mu_);
    const auto it = std::find_if(completed_cmds_.begin(), completed_cmds_.end(),
                                 [cmd_seq](const CommandResult& r) { return r.cmd_seq == cmd_seq; });
    if (it == completed_cmds_.end()) return std::nullopt;
    auto result = std::move(*it);
    completed_cmds_.erase(it);
    return result;
}

std::vector<CommandResult> WindowSync::take_command_results() {
    std::lock_guard<std::mutex> g(mu_);
    std::vector<CommandResult> out = std::move(completed_cmds_);
    completed_cmds_.clear();
    return out;
}

std::size_t WindowSync::pending_command_count() const { std::lock_guard<std::mutex> g(mu_); return pending_cmds_.size(); }
std::uint64_t WindowSync::out_of_order_refusals() const { std::lock_guard<std::mutex> g(mu_); return out_of_order_refusals_; }
std::uint64_t WindowSync::snapshots_applied() const { std::lock_guard<std::mutex> g(mu_); return snapshots_applied_; }
std::uint64_t WindowSync::deltas_applied() const { std::lock_guard<std::mutex> g(mu_); return deltas_applied_; }

}  // namespace nexus::app::sync
