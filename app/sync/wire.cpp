#include "wire.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace nexus::app::sync {

const char* code_name(Code code) noexcept {
    switch (code) {
        case Code::Ok: return "ok";
        case Code::Refused: return "refused";
        case Code::NotFound: return "not_found";
        case Code::Failed: return "failed";
        case Code::Busy: return "busy";
        case Code::Closed: return "closed";
        case Code::VersionMismatch: return "version_mismatch";
        case Code::OutOfOrder: return "out_of_order";
        case Code::GapCompacted: return "gap_compacted";
        case Code::AckEvicted: return "ack_evicted";
    }
    return "unknown";
}

std::string version_refusal(const SyncVersion& local, const SyncVersion& remote, bool local_is_server) {
    // Which end is too old: the one whose major is below what the other needs.
    const bool remote_too_old = remote.wire_major < local.min_reader_major;
    const bool remote_is_server = !local_is_server;
    const bool server_too_old = remote_too_old == remote_is_server;
    const SyncVersion& old_end = remote_too_old ? remote : local;
    const unsigned needs = remote_too_old ? local.min_reader_major : remote.min_reader_major;
    char buf[200];
    std::snprintf(buf, sizeof(buf),
                  "The %s is too old for this %s (it speaks sync wire %u, and the %s needs %u or later): update the %s.",
                  server_too_old ? "sync server" : "window", server_too_old ? "window" : "sync server",
                  static_cast<unsigned>(old_end.wire_major), server_too_old ? "window" : "server", needs,
                  server_too_old ? "server" : "window");
    return buf;
}

MemoryChannelPair::MemoryChannelPair() {
    for (const char* ch : {kChannelState, kChannelCmd, kChannelBlob}) {
        w2s_[ch].buf.reserve(16384);
        s2w_[ch].buf.reserve(16384);
    }
}

Status MemoryChannelPair::Endpoint::send(const std::string& channel, const void* data, std::size_t size) {
    if (!data && size > 0) return Status::make(Code::Refused, "null send buffer");
    if (size == 0) return Status::ok();
    std::lock_guard<std::mutex> g(pair_.mu_);
    if (pair_.outage_) return Status::ok();
    auto& q = server_side_ ? pair_.s2w_[channel] : pair_.w2s_[channel];
    if (q.available() == 0) q.reset_keep_cap();
    else if (q.head >= 8192 && q.head * 2 >= q.buf.size()) {
        const std::size_t rem = q.available();
        std::memmove(q.buf.data(), q.buf.data() + q.head, rem);
        q.buf.resize(rem);
        q.head = 0;
    }
    const auto* p = static_cast<const std::uint8_t*>(data);
    q.buf.insert(q.buf.end(), p, p + size);
    return Status::ok();
}

Status MemoryChannelPair::Endpoint::receive(const std::string& channel, void* data, std::size_t capacity,
                                            std::size_t& out_got) {
    out_got = 0;
    if (!data && capacity > 0) return Status::make(Code::Refused, "null receive buffer");
    if (capacity == 0) return Status::ok();
    std::lock_guard<std::mutex> g(pair_.mu_);
    if (server_side_ && pair_.held_w2s_.count(channel) > 0) return Status::ok();
    auto& m = server_side_ ? pair_.w2s_ : pair_.s2w_;
    auto it = m.find(channel);
    if (it == m.end() || it->second.available() == 0) return Status::ok();
    auto& q = it->second;
    std::size_t limit = capacity;
    if (pair_.max_read_chunk_ > 0 && pair_.max_read_chunk_ < limit) limit = pair_.max_read_chunk_;
    const std::size_t take = std::min(limit, q.available());
    std::memcpy(data, q.buf.data() + q.head, take);
    q.head += take;
    if (q.head == q.buf.size()) q.reset_keep_cap();
    out_got = take;
    return Status::ok();
}

void MemoryChannelPair::inject_server_to_window(const std::string& ch, store::ByteSpan bytes) {
    std::lock_guard<std::mutex> g(mu_);
    auto& q = s2w_[ch];
    if (q.available() == 0) q.reset_keep_cap();
    q.buf.insert(q.buf.end(), bytes.begin(), bytes.end());
}

void MemoryChannelPair::inject_window_to_server(const std::string& ch, store::ByteSpan bytes) {
    std::lock_guard<std::mutex> g(mu_);
    auto& q = w2s_[ch];
    if (q.available() == 0) q.reset_keep_cap();
    q.buf.insert(q.buf.end(), bytes.begin(), bytes.end());
}

// A dropped link loses what was in flight both ways, as a real one does.
void MemoryChannelPair::Endpoint::drop_link(const std::string& why) {
    std::lock_guard<std::mutex> g(pair_.mu_);
    for (auto& [ch, q] : pair_.w2s_) q.reset_keep_cap();
    for (auto& [ch, q] : pair_.s2w_) q.reset_keep_cap();
    ++pair_.links_dropped_;
    pair_.last_drop_reason_ = why;
}

void MemoryChannelPair::drop_channel_queues(const std::string& ch) {
    std::lock_guard<std::mutex> g(mu_);
    if (auto it = w2s_.find(ch); it != w2s_.end()) it->second.reset_keep_cap();
    if (auto it = s2w_.find(ch); it != s2w_.end()) it->second.reset_keep_cap();
}

namespace wire {

void write_version(store::Writer& w, const SyncVersion& v) {
    w.u16(v.wire_major);
    w.u16(v.wire_minor);
    w.u16(v.min_reader_major);
    w.u32(v.core_version);
    w.u32(v.interface_version);
    w.u32(v.engine_version);
}

bool read_version(store::Reader& r, SyncVersion& v) {
    v.wire_major = r.u16();
    v.wire_minor = r.u16();
    v.min_reader_major = r.u16();
    v.core_version = r.u32();
    v.interface_version = r.u32();
    v.engine_version = r.u32();
    return r.ok();
}

namespace {
void put_u16_le(store::Bytes& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xffu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xffu));
}
void put_u32_le(store::Bytes& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xffu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xffu));
}
}  // namespace

void encode_frame_into(store::Bytes& out_frame, store::Bytes& scratch_inner,
                       const SyncVersion& ver, MsgType type, store::ByteSpan body) {
    scratch_inner.clear();
    scratch_inner.reserve(19u + body.size());
    put_u16_le(scratch_inner, ver.wire_major);
    put_u16_le(scratch_inner, ver.wire_minor);
    put_u16_le(scratch_inner, ver.min_reader_major);
    put_u32_le(scratch_inner, ver.core_version);
    put_u32_le(scratch_inner, ver.interface_version);
    put_u32_le(scratch_inner, ver.engine_version);
    scratch_inner.push_back(static_cast<std::uint8_t>(type));
    scratch_inner.insert(scratch_inner.end(), body.begin(), body.end());
    const std::uint32_t crc = store::crc32c(scratch_inner);

    out_frame.clear();
    out_frame.reserve(12u + scratch_inner.size());
    put_u32_le(out_frame, kFrameMagic);
    put_u32_le(out_frame, static_cast<std::uint32_t>(scratch_inner.size()));
    out_frame.insert(out_frame.end(), scratch_inner.begin(), scratch_inner.end());
    put_u32_le(out_frame, crc);
}

store::Bytes encode_frame(const SyncVersion& ver, MsgType type, store::ByteSpan body) {
    store::Bytes out_frame;
    store::Bytes scratch_inner;
    encode_frame_into(out_frame, scratch_inner, ver, type, body);
    return out_frame;
}

MsgType frame_type(const store::Bytes& frame) {
    // Magic and length (4 bytes each), then the version (three of 2 bytes, three of 4).
    constexpr std::size_t kTypeAt = 8u + 18u;
    return frame.size() > kTypeAt ? static_cast<MsgType>(frame[kTypeAt]) : MsgType{};
}

FrameTaker::~FrameTaker() {
    if (head_ >= buf_.size()) {
        buf_.clear();
    } else if (head_ != 0) {
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(head_));
    }
}

bool holds_frame(const std::vector<std::uint8_t>& rx_buf) {
    if (rx_buf.size() < 8) return false;
    const std::size_t payload_len = store::get_u32(rx_buf.data() + 4);
    return store::get_u32(rx_buf.data()) != kFrameMagic || payload_len > kMaxFrameBytes ||
           rx_buf.size() >= 8u + payload_len + 4u;
}

Status FrameTaker::next(FrameHeader& out_hdr, store::Bytes& out_body, bool& out_got) {
    out_got = false;
    out_body.clear();
    const std::size_t held = buf_.size() - std::min(head_, buf_.size());
    const auto refuse = [this](const char* why) {
        buf_.clear();
        head_ = 0;
        return Status::make(Code::Failed, why);
    };
    if (held < 8) return Status::ok();
    const std::uint8_t* at = buf_.data() + head_;
    if (store::get_u32(at) != kFrameMagic) return refuse("bad sync frame magic");
    const std::uint32_t payload_len = store::get_u32(at + 4);
    if (payload_len < kFrameHeadBytes || payload_len > kMaxFrameBytes) return refuse("invalid sync frame length");
    const std::size_t total = 8u + static_cast<std::size_t>(payload_len) + 4u;
    if (held < total) return Status::ok();

    const store::ByteSpan payload(at + 8, payload_len);
    if (store::crc32c(payload) != store::get_u32(at + 8 + payload_len)) return refuse("sync frame CRC mismatch");

    store::Reader r(payload);
    if (!read_version(r, out_hdr.version)) return refuse("truncated sync header");
    const std::uint8_t raw_type = r.u8();
    if (!r.ok() || raw_type < static_cast<std::uint8_t>(MsgType::WindowHello) ||
        raw_type > static_cast<std::uint8_t>(MsgType::HistoryPage)) {
        return refuse("invalid sync message type");
    }
    out_hdr.type = static_cast<MsgType>(raw_type);
    out_body.assign(payload.data() + (payload_len - r.remaining()), payload.data() + payload_len);
    head_ += total;
    out_got = true;
    return Status::ok();
}

Status pop_frame(std::vector<std::uint8_t>& rx_buf, FrameHeader& out_hdr, store::Bytes& out_body, bool& out_got) {
    return FrameTaker(rx_buf).next(out_hdr, out_body, out_got);
}

store::Bytes encode_window_handover(const SyncVersion& ver, const std::string& client_id, std::uint64_t applied_seq,
                                    std::uint64_t next_cmd_seq, const std::map<std::string, store::SchemaVersion>& kinds,
                                    const std::map<store::RecordKey, store::Record>& records,
                                    const std::vector<SyncCommand>& pending_cmds,
                                    const std::map<std::string, store::Bytes>& blobs,
                                    std::uint64_t client_epoch,
                                    const std::map<std::uint64_t, std::uint64_t>& history_first) {
    store::Writer w;
    w.u32(kHandoverMagic);
    write_version(w, ver);
    w.str(client_id);
    w.u64(applied_seq);
    w.u64(next_cmd_seq);
    w.u32(static_cast<std::uint32_t>(kinds.size()));
    for (const auto& [k, sv] : kinds) {
        w.str(k);
        w.u16(sv.major);
        w.u16(sv.minor);
        w.u16(sv.min_reader_major);
    }
    w.u32(static_cast<std::uint32_t>(records.size()));
    for (const auto& [rk, rec] : records) {
        w.str(rec.kind);
        w.str(rec.key);
        w.u64(rec.version);
        w.u16(rec.schema.major);
        w.u16(rec.schema.minor);
        w.u16(rec.schema.min_reader_major);
        w.bytes(rec.value);
    }
    w.u32(static_cast<std::uint32_t>(pending_cmds.size()));
    for (const auto& cmd : pending_cmds) {
        w.str(cmd.client_id);
        w.u64(cmd.cmd_seq);
        w.str(cmd.name);
        w.bytes(cmd.payload);
    }
    w.u32(static_cast<std::uint32_t>(blobs.size()));
    for (const auto& [bid, bdata] : blobs) {
        w.str(bid);
        w.bytes(bdata);
    }
    w.u64(client_epoch);
    if (!history_first.empty()) {
        w.u32(static_cast<std::uint32_t>(history_first.size()));
        for (const auto& [sid, first] : history_first) {
            w.u64(sid);
            w.u64(first);
        }
    }
    std::uint32_t crc = store::crc32c(w.out());
    w.u32(crc);
    return w.take();
}

Status decode_window_handover(store::ByteSpan data, const SyncVersion& expected_local, SyncVersion& out_ver,
                              std::string& out_client_id, std::uint64_t& out_applied_seq,
                              std::uint64_t& out_next_cmd_seq, std::map<std::string, store::SchemaVersion>& out_kinds,
                              std::map<store::RecordKey, store::Record>& out_records,
                              std::vector<SyncCommand>& out_pending_cmds,
                              std::map<std::string, store::Bytes>& out_blobs,
                              std::uint64_t* out_client_epoch,
                              std::map<std::uint64_t, std::uint64_t>* out_history_first) {
    if (data.size() < 8) return Status::make(Code::Refused, "handover too short");
    std::size_t body_len = data.size() - 4;
    if (store::crc32c(data.subspan(0, body_len)) != store::get_u32(data.data() + body_len)) {
        return Status::make(Code::Failed, "handover CRC mismatch");
    }
    store::Reader r(data.subspan(0, body_len));
    if (r.u32() != kHandoverMagic) return Status::make(Code::Refused, "bad handover magic");
    if (!read_version(r, out_ver)) return Status::make(Code::Failed, "bad handover version");
    // A handover is read, not linked to: one written by an older window (wire 1, no epoch) is
    // taken; one this window cannot read is refused.
    if (!SyncVersion::readable(expected_local, out_ver)) {
        return Status::make(Code::VersionMismatch, "handover version incompatible");
    }
    out_client_id = r.str();
    out_applied_seq = r.u64();
    out_next_cmd_seq = r.u64();

    out_kinds.clear();
    std::uint32_t kcount = r.u32();
    for (std::uint32_t i = 0; i < kcount && r.ok(); ++i) {
        std::string k = r.str();
        store::SchemaVersion sv{r.u16(), r.u16(), r.u16()};
        out_kinds.emplace(std::move(k), sv);
    }

    out_records.clear();
    std::uint32_t rcount = r.u32();
    for (std::uint32_t i = 0; i < rcount && r.ok(); ++i) {
        store::Record rec;
        rec.kind = r.str();
        rec.key = r.str();
        rec.version = r.u64();
        rec.schema = {r.u16(), r.u16(), r.u16()};
        rec.value = r.bytes();
        out_records.emplace(store::RecordKey{rec.kind, rec.key}, std::move(rec));
    }

    out_pending_cmds.clear();
    std::uint32_t ccount = r.u32();
    for (std::uint32_t i = 0; i < ccount && r.ok(); ++i) {
        SyncCommand cmd;
        cmd.client_id = r.str();
        cmd.cmd_seq = r.u64();
        cmd.name = r.str();
        cmd.payload = r.bytes();
        out_pending_cmds.push_back(std::move(cmd));
    }

    out_blobs.clear();
    std::uint32_t bcount = r.u32();
    for (std::uint32_t i = 0; i < bcount && r.ok(); ++i) {
        std::string bid = r.str();
        store::Bytes bd = r.bytes();
        out_blobs.emplace(std::move(bid), std::move(bd));
    }
    std::uint64_t ep = 0;
    if (r.ok() && !r.done()) ep = r.u64();
    if (out_client_epoch) *out_client_epoch = ep;
    if (out_history_first) out_history_first->clear();
    if (r.ok() && !r.done()) {
        const std::uint32_t n = r.u32();
        for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
            const std::uint64_t sid = r.u64();
            const std::uint64_t first = r.u64();
            if (r.ok() && out_history_first) (*out_history_first)[sid] = first;
        }
    }
    if (!r.ok() || !r.done()) return Status::make(Code::Failed, "corrupt handover payload");
    return Status::ok();
}

}  // namespace wire
}  // namespace nexus::app::sync
