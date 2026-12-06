#include "wire.h"

#include <algorithm>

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

WindowSync::WindowSync(ChannelTransport& transport, WindowOptions opts)
    : transport_(transport), opts_(std::move(opts)) {}

void WindowSync::observe(SyncStep step, std::uint64_t seq, std::uint64_t cmd_seq, std::size_t count) {
    if (opts_.observer) opts_.observer->on_step({step, seq, cmd_seq, count});
}

Status WindowSync::send_hello(bool force_resync) {
    std::lock_guard<std::mutex> g(mu_);
    if (opts_.client_id.empty()) return Status::make(Code::Refused, "empty client_id");
    store::Writer w;
    w.str(opts_.client_id);
    w.u64(applied_seq_);
    w.u64(next_cmd_seq_);
    w.u8(force_resync ? 1 : 0);
    store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::WindowHello, w.out());
    Status s = transport_.send(kChannelState, frame.data(), frame.size());
    if (s.is_ok()) {
        needs_hello_ = false;
        observe(SyncStep::SendHello, applied_seq_, next_cmd_seq_, force_resync ? 1 : 0);
    }
    return s;
}

void WindowSync::on_link_reconnected() {
    std::lock_guard<std::mutex> g(mu_);
    needs_hello_ = true;
    for (auto& cmd : pending_cmds_) cmd.sent = false;
}

Status WindowSync::send_command(const std::string& name, store::ByteSpan payload, std::uint64_t* out_cmd_seq) {
    if (name.empty()) return Status::make(Code::Refused, "empty command name");
    std::lock_guard<std::mutex> g(mu_);
    std::uint64_t seq = ++next_cmd_seq_;
    pending_cmds_.push_back(PendingCmd{seq, name, store::Bytes(payload.begin(), payload.end()), false});
    if (out_cmd_seq) *out_cmd_seq = seq;
    observe(SyncStep::SendCmd, applied_seq_, seq, payload.size());
    return flush_pending_commands();
}

Status WindowSync::flush_pending_commands() {
    for (auto& cmd : pending_cmds_) {
        if (cmd.sent) continue;
        store::Writer w;
        w.str(opts_.client_id);
        w.u64(cmd.cmd_seq);
        w.str(cmd.name);
        w.bytes(cmd.payload);
        store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::Command, w.out());
        Status s = transport_.send(kChannelCmd, frame.data(), frame.size());
        if (!s.is_ok()) return s;
        cmd.sent = true;
    }
    return Status::ok();
}

Status WindowSync::request_blob(const std::string& blob_id) {
    if (blob_id.empty()) return Status::make(Code::Refused, "empty blob_id");
    store::Writer w;
    w.str(blob_id);
    store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::BlobRequest, w.out());
    return transport_.send(kChannelBlob, frame.data(), frame.size());
}



Status WindowSync::handle_server_hello(store::ByteSpan body) {
    store::Reader r(body);
    bool resumed = r.u8() != 0;
    std::uint64_t srv_seq = r.u64();
    std::uint64_t floor = r.u64();
    (void)floor;
    if (!r.ok() || !r.done()) return Status::make(Code::Failed, "malformed ServerHello");
    if (resumed && srv_seq == applied_seq_) ready_ = true;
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
    for (std::uint32_t i = 0; i < rcount && r.ok(); ++i) {
        store::Record rec;
        rec.kind = r.str();
        rec.key = r.str();
        rec.version = r.u64();
        rec.schema = read_schema(r);
        rec.value = r.bytes();
        staging_.kinds[rec.kind] = rec.schema;
        staging_.records[store::RecordKey{rec.kind, rec.key}] = std::move(rec);
    }
    if (!r.ok() || !r.done()) return Status::make(Code::Failed, "malformed SnapshotChunk");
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
    ready_ = true;
    ++snapshots_applied_;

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

Status WindowSync::handle_delta_batch(store::ByteSpan body) {
    store::Reader r(body);
    std::uint64_t prev_seq = r.u64();
    std::uint64_t tx_seq = r.u64();
    std::uint32_t ev_count = r.u32();
    std::vector<store::WatchEvent> events;
    events.reserve(ev_count);
    for (std::uint32_t i = 0; i < ev_count && r.ok(); ++i) {
        auto op = static_cast<store::HistoryOp>(r.u8());
        std::string kind = r.str();
        std::string key = r.str();
        if (op == store::HistoryOp::Put) {
            std::uint64_t ver = r.u64();
            store::SchemaVersion sv = read_schema(r);
            store::Bytes val = r.bytes();
            events.push_back(store::WatchEvent{tx_seq, op, std::move(kind), std::move(key), ver, sv, std::move(val)});
        } else if (op == store::HistoryOp::Erase) {
            events.push_back(store::WatchEvent{tx_seq, op, std::move(kind), std::move(key), 0, {}, {}});
        } else {
            return Status::make(Code::Failed, "bad delta history op");
        }
    }
    if (!r.ok() || !r.done()) return Status::make(Code::Failed, "malformed DeltaBatch");

    if (tx_seq <= applied_seq_) return Status::ok();
    if (prev_seq != applied_seq_ || tx_seq != prev_seq + 1) {
        ++out_of_order_refusals_;
        observe(SyncStep::RefuseOutOfOrder, tx_seq, 0, 1);
        store::Writer wr;
        wr.str(opts_.client_id);
        wr.u64(applied_seq_);
        store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::ResyncRequest, wr.out());
        transport_.send(kChannelState, frame.data(), frame.size());
        return Status::make(Code::OutOfOrder, "out-of-order delta seq refused");
    }

    for (const auto& ev : events) {
        store::RecordKey rk{ev.kind, ev.key};
        if (ev.op == store::HistoryOp::Put) {
            kinds_[ev.kind] = ev.schema;
            records_[rk] = store::Record{ev.kind, ev.key, ev.version, ev.schema, ev.value};
        } else {
            records_.erase(rk);
        }
    }
    applied_seq_ = tx_seq;
    ready_ = true;
    ++deltas_applied_;
    observe(SyncStep::ApplyDelta, applied_seq_, 0, events.size());
    if (!events.empty() && !watchers_.empty()) queued_watches_.push_back({tx_seq, events});
    return Status::ok();
}

Status WindowSync::handle_command_ack(store::ByteSpan body) {
    store::Reader r(body);
    std::string client_id = r.str();
    std::uint64_t cmd_seq = r.u64();
    bool accepted = r.u8() != 0;
    std::uint32_t code = r.u32();
    store::Bytes payload = r.bytes();
    if (!r.ok() || !r.done() || client_id != opts_.client_id) return Status::make(Code::Refused, "bad CommandAck");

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
    if (!r.ok() || !r.done() || blob_id.empty()) return Status::make(Code::Failed, "malformed BlobChunk");

    auto& sb = staging_blobs_[blob_id];
    if (offset == 0) {
        sb.active = true;
        sb.total_size = total_size;
        sb.crc = crc;
        sb.bytes.clear();
    }
    if (!sb.active || sb.total_size != total_size || sb.crc != crc || offset != sb.bytes.size()) {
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
        staging_blobs_.erase(blob_id);
        observe(SyncStep::SyncBlob, applied_seq_, 0, blobs_[blob_id].size());
    }
    return Status::ok();
}

Status WindowSync::handle_sync_error(store::ByteSpan body) {
    store::Reader r(body);
    Code code = static_cast<Code>(r.u32());
    std::string msg = r.str();
    if (!r.ok() || !r.done()) return Status::make(Code::Failed, "malformed SyncError");
    last_error_ = Status::make(code, std::move(msg));
    if (code == Code::VersionMismatch) observe(SyncStep::VersionRefused, applied_seq_, 0, 1);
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
        buf.insert(buf.end(), scratch, scratch + got);
        if (buf.size() > kMaxFrameBytes + 64u) {
            buf.clear();
            return Status::make(Code::Failed, "window rx buffer exceeded limit");
        }
    }

    for (;;) {
        wire::FrameHeader hdr;
        store::Bytes body;
        bool got_frame = false;
        Status ps = wire::pop_frame(buf, hdr, body, got_frame);
        if (!ps.is_ok()) { last_error_ = ps; return ps; }
        if (!got_frame) break;
        if (!SyncVersion::compatible(opts_.version, hdr.version)) {
            observe(SyncStep::VersionRefused, applied_seq_, 0, 1);
            last_error_ = Status::make(Code::VersionMismatch, "server sync version incompatible");
            return last_error_;
        }
        Status hs;
        switch (hdr.type) {
            case wire::MsgType::ServerHello: hs = handle_server_hello(body); break;
            case wire::MsgType::SnapshotBegin: hs = handle_snapshot_begin(body); break;
            case wire::MsgType::SnapshotChunk: hs = handle_snapshot_chunk(body); break;
            case wire::MsgType::SnapshotEnd: hs = handle_snapshot_end(body); break;
            case wire::MsgType::DeltaBatch: hs = handle_delta_batch(body); break;
            case wire::MsgType::CommandAck: hs = handle_command_ack(body); break;
            case wire::MsgType::BlobChunk: hs = handle_blob_chunk(body); break;
            case wire::MsgType::SyncError: hs = handle_sync_error(body); break;
            default: hs = Status::make(Code::Refused, "unexpected server message type"); break;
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
        if (needs_hello_) {
            store::Writer w;
            w.str(opts_.client_id);
            w.u64(applied_seq_);
            w.u64(next_cmd_seq_);
            w.u8(0);
            store::Bytes frame = wire::encode_frame(opts_.version, wire::MsgType::WindowHello, w.out());
            Status s = transport_.send(kChannelState, frame.data(), frame.size());
            if (!s.is_ok()) return s;
            needs_hello_ = false;
            observe(SyncStep::SendHello, applied_seq_, next_cmd_seq_, 0);
        }
        final_status = flush_pending_commands();
        if (final_status.is_ok()) final_status = pump_channel(kChannelState);
        if (final_status.is_ok()) final_status = pump_channel(kChannelCmd);
        if (final_status.is_ok()) final_status = pump_channel(kChannelBlob);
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

Status WindowSync::save_handover(store::Bytes& out) const {
    std::lock_guard<std::mutex> g(mu_);
    std::vector<SyncCommand> cmds;
    cmds.reserve(pending_cmds_.size());
    for (const auto& p : pending_cmds_) cmds.push_back(SyncCommand{opts_.client_id, p.cmd_seq, p.name, p.payload});
    out = wire::encode_window_handover(opts_.version, opts_.client_id, applied_seq_, next_cmd_seq_,
                                       kinds_, records_, cmds, blobs_);
    if (opts_.observer) opts_.observer->on_step({SyncStep::SaveHandover, applied_seq_, next_cmd_seq_, cmds.size()});
    return Status::ok();
}

Status WindowSync::restore_handover(store::ByteSpan data) {
    SyncVersion ver;
    std::string cid;
    std::uint64_t app_seq = 0, ncmd = 0;
    std::map<std::string, store::SchemaVersion> kmap;
    std::map<store::RecordKey, store::Record> rmap;
    std::vector<SyncCommand> cmds;
    std::map<std::string, store::Bytes> bmap;
    Status ds = wire::decode_window_handover(data, opts_.version, ver, cid, app_seq, ncmd, kmap, rmap, cmds, bmap);
    if (!ds.is_ok()) {
        if (ds.code == Code::VersionMismatch) observe(SyncStep::VersionRefused, app_seq, 0, 1);
        return ds;
    }

    std::lock_guard<std::mutex> g(mu_);
    opts_.client_id = std::move(cid);
    applied_seq_ = app_seq;
    next_cmd_seq_ = ncmd;
    kinds_ = std::move(kmap);
    records_ = std::move(rmap);
    blobs_ = std::move(bmap);
    pending_cmds_.clear();
    for (auto& cmd : cmds) {
        pending_cmds_.push_back(PendingCmd{cmd.cmd_seq, std::move(cmd.name), std::move(cmd.payload), false});
    }
    staging_ = StagingSnapshot{};
    staging_blobs_.clear();
    rx_frames_.clear();
    queued_watches_.clear();
    needs_hello_ = true;
    ready_ = false;
    last_error_ = Status::ok();
    observe(SyncStep::RestoreHandover, applied_seq_, next_cmd_seq_, pending_cmds_.size());
    return Status::ok();
}

std::uint64_t WindowSync::applied_seq() const { std::lock_guard<std::mutex> g(mu_); return applied_seq_; }
bool WindowSync::ready() const { std::lock_guard<std::mutex> g(mu_); return ready_; }
Status WindowSync::last_error() const { std::lock_guard<std::mutex> g(mu_); return last_error_; }

std::optional<store::Record> WindowSync::get(const std::string& kind, const std::string& key) const {
    std::lock_guard<std::mutex> g(mu_);
    auto it = records_.find(store::RecordKey{kind, key});
    return it == records_.end() ? std::nullopt : std::optional<store::Record>(it->second);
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

std::optional<store::Bytes> WindowSync::get_blob(const std::string& blob_id) const {
    std::lock_guard<std::mutex> g(mu_);
    auto it = blobs_.find(blob_id);
    return it == blobs_.end() ? std::nullopt : std::optional<store::Bytes>(it->second);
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
