#include "wire.h"

#include <algorithm>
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
    }
    return "unknown";
}

Status MemoryChannelPair::Endpoint::send(const std::string& channel, const void* data, std::size_t size) {
    if (!data && size > 0) return Status::make(Code::Refused, "null send buffer");
    if (size == 0) return Status::ok();
    std::lock_guard<std::mutex> g(pair_.mu_);
    if (pair_.outage_) return Status::ok();
    auto& q = server_side_ ? pair_.s2w_[channel] : pair_.w2s_[channel];
    const auto* p = static_cast<const std::uint8_t*>(data);
    q.insert(q.end(), p, p + size);
    return Status::ok();
}

Status MemoryChannelPair::Endpoint::receive(const std::string& channel, void* data, std::size_t capacity,
                                            std::size_t& out_got) {
    out_got = 0;
    if (!data && capacity > 0) return Status::make(Code::Refused, "null receive buffer");
    if (capacity == 0) return Status::ok();
    std::lock_guard<std::mutex> g(pair_.mu_);
    auto& q = server_side_ ? pair_.w2s_[channel] : pair_.s2w_[channel];
    if (q.empty()) return Status::ok();
    std::size_t limit = capacity;
    if (pair_.max_read_chunk_ > 0 && pair_.max_read_chunk_ < limit) limit = pair_.max_read_chunk_;
    std::size_t take = std::min(limit, q.size());
    auto* dst = static_cast<std::uint8_t*>(data);
    for (std::size_t i = 0; i < take; ++i) {
        dst[i] = q.front();
        q.pop_front();
    }
    out_got = take;
    return Status::ok();
}

void MemoryChannelPair::inject_server_to_window(const std::string& ch, store::ByteSpan bytes) {
    std::lock_guard<std::mutex> g(mu_);
    auto& q = s2w_[ch];
    q.insert(q.end(), bytes.begin(), bytes.end());
}

void MemoryChannelPair::inject_window_to_server(const std::string& ch, store::ByteSpan bytes) {
    std::lock_guard<std::mutex> g(mu_);
    auto& q = w2s_[ch];
    q.insert(q.end(), bytes.begin(), bytes.end());
}

void MemoryChannelPair::drop_channel_queues(const std::string& ch) {
    std::lock_guard<std::mutex> g(mu_);
    w2s_.erase(ch);
    s2w_.erase(ch);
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

store::Bytes encode_frame(const SyncVersion& ver, MsgType type, store::ByteSpan body) {
    store::Writer inner;
    write_version(inner, ver);
    inner.u8(static_cast<std::uint8_t>(type));
    inner.raw(body);
    const store::Bytes& inner_bytes = inner.out();
    std::uint32_t crc = store::crc32c(inner_bytes);

    store::Writer outer;
    outer.u32(kFrameMagic);
    outer.u32(static_cast<std::uint32_t>(inner_bytes.size()));
    outer.raw(inner_bytes);
    outer.u32(crc);
    return outer.take();
}

Status pop_frame(std::vector<std::uint8_t>& rx_buf, FrameHeader& out_hdr, store::Bytes& out_body, bool& out_got) {
    out_got = false;
    out_body.clear();
    if (rx_buf.size() < 8) return Status::ok();
    std::uint32_t magic = store::get_u32(rx_buf.data());
    if (magic != kFrameMagic) {
        rx_buf.clear();
        return Status::make(Code::Failed, "bad sync frame magic");
    }
    std::uint32_t payload_len = store::get_u32(rx_buf.data() + 4);
    if (payload_len < 19 || payload_len > kMaxFrameBytes) {
        rx_buf.clear();
        return Status::make(Code::Failed, "invalid sync frame length");
    }
    std::size_t total = 8u + static_cast<std::size_t>(payload_len) + 4u;
    if (rx_buf.size() < total) return Status::ok();

    store::ByteSpan payload(rx_buf.data() + 8, payload_len);
    std::uint32_t want_crc = store::get_u32(rx_buf.data() + 8 + payload_len);
    if (store::crc32c(payload) != want_crc) {
        rx_buf.clear();
        return Status::make(Code::Failed, "sync frame CRC mismatch");
    }

    store::Reader r(payload);
    if (!read_version(r, out_hdr.version)) {
        rx_buf.clear();
        return Status::make(Code::Failed, "truncated sync header");
    }
    out_hdr.type = static_cast<MsgType>(r.u8());
    if (!r.ok()) {
        rx_buf.clear();
        return Status::make(Code::Failed, "truncated sync message type");
    }
    std::size_t rem = r.remaining();
    out_body.assign(payload.data() + (payload_len - rem), payload.data() + payload_len);
    rx_buf.erase(rx_buf.begin(), rx_buf.begin() + static_cast<std::ptrdiff_t>(total));
    out_got = true;
    return Status::ok();
}

store::Bytes encode_window_handover(const SyncVersion& ver, const std::string& client_id, std::uint64_t applied_seq,
                                    std::uint64_t next_cmd_seq, const std::map<std::string, store::SchemaVersion>& kinds,
                                    const std::map<store::RecordKey, store::Record>& records,
                                    const std::vector<SyncCommand>& pending_cmds,
                                    const std::map<std::string, store::Bytes>& blobs) {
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
    std::uint32_t crc = store::crc32c(w.out());
    w.u32(crc);
    return w.take();
}

Status decode_window_handover(store::ByteSpan data, const SyncVersion& expected_local, SyncVersion& out_ver,
                              std::string& out_client_id, std::uint64_t& out_applied_seq,
                              std::uint64_t& out_next_cmd_seq, std::map<std::string, store::SchemaVersion>& out_kinds,
                              std::map<store::RecordKey, store::Record>& out_records,
                              std::vector<SyncCommand>& out_pending_cmds,
                              std::map<std::string, store::Bytes>& out_blobs) {
    if (data.size() < 8) return Status::make(Code::Refused, "handover too short");
    std::size_t body_len = data.size() - 4;
    if (store::crc32c(data.subspan(0, body_len)) != store::get_u32(data.data() + body_len)) {
        return Status::make(Code::Failed, "handover CRC mismatch");
    }
    store::Reader r(data.subspan(0, body_len));
    if (r.u32() != kHandoverMagic) return Status::make(Code::Refused, "bad handover magic");
    if (!read_version(r, out_ver)) return Status::make(Code::Failed, "bad handover version");
    if (!SyncVersion::compatible(expected_local, out_ver)) {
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
    if (!r.ok() || !r.done()) return Status::make(Code::Failed, "corrupt handover payload");
    return Status::ok();
}

}  // namespace wire
}  // namespace nexus::app::sync
