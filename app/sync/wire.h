#pragma once

#include "sync.h"

#include <cstdint>
#include <string>
#include <vector>

namespace nexus::app::sync::wire {

inline constexpr std::uint32_t kFrameMagic = 0x5953584Eu;     // "NXSY"
inline constexpr std::uint32_t kHandoverMagic = 0x31485953u;  // "SYH1"

enum class MsgType : std::uint8_t {
    WindowHello = 1,
    ServerHello = 2,
    SnapshotBegin = 3,
    SnapshotChunk = 4,
    SnapshotEnd = 5,
    DeltaBatch = 6,
    Command = 7,
    CommandAck = 8,
    ResyncRequest = 9,
    BlobRequest = 10,
    BlobChunk = 11,
    SyncError = 12,
    // window -> server: client_id, client_epoch, acked watermark. Lets the server mark a dedup
    // record drained without waiting for a reconnect.
    CommandWatermark = 13,
    // Opt-in extensions live outside the original contiguous message range.
    UiBundle = 32,  // server -> window, raw bundle bytes on sync.state
};

// Also used when narrowing an existing replica while the next snapshot is in flight.
bool project_transcript(TranscriptView view, store::Bytes& value, bool text_only);

struct FrameHeader {
    SyncVersion version;
    MsgType type = MsgType::WindowHello;
};

[[nodiscard]] store::Bytes encode_frame(const SyncVersion& ver, MsgType type, store::ByteSpan body);
void encode_frame_into(store::Bytes& out_frame, store::Bytes& scratch_inner,
                       const SyncVersion& ver, MsgType type, store::ByteSpan body);
[[nodiscard]] Status pop_frame(std::vector<std::uint8_t>& rx_buf, FrameHeader& out_hdr, store::Bytes& out_body, bool& out_got);

void write_version(store::Writer& w, const SyncVersion& v);
bool read_version(store::Reader& r, SyncVersion& v);

store::Bytes encode_window_handover(const SyncVersion& ver, const std::string& client_id, std::uint64_t applied_seq,
                                    std::uint64_t next_cmd_seq, const std::map<std::string, store::SchemaVersion>& kinds,
                                    const std::map<store::RecordKey, store::Record>& records,
                                    const std::vector<SyncCommand>& pending_cmds,
                                    const std::map<std::string, store::Bytes>& blobs,
                                    std::uint64_t client_epoch = 0);
[[nodiscard]] Status decode_window_handover(store::ByteSpan data, const SyncVersion& expected_local, SyncVersion& out_ver,
                              std::string& out_client_id, std::uint64_t& out_applied_seq,
                              std::uint64_t& out_next_cmd_seq, std::map<std::string, store::SchemaVersion>& out_kinds,
                              std::map<store::RecordKey, store::Record>& out_records,
                              std::vector<SyncCommand>& out_pending_cmds,
                              std::map<std::string, store::Bytes>& out_blobs,
                              std::uint64_t* out_client_epoch = nullptr);

}  // namespace nexus::app::sync::wire
