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
    // server -> window (wire 2.1): blob_id, reason. The server will not send that blob: the reason
    // is a code the window words (scripts/views/reply_images.star). Sent only to a window whose
    // hello says wire minor 1 or later; an older window gets the SyncError it always got.
    BlobRefused = 14,
    // window -> server (wire 2.2), on sync.blob: upload_id, session, name, total, offset, data. One chunk of a
    // file the window sends (an attachment); the window sends the next only when the server has answered.
    UploadChunk = 15,
    // server -> window (wire 2.2), on sync.blob: upload_id, state (0 more, 1 placed, 2 refused), the bytes taken
    // so far, text (placed: the path; refused: a code the window words, scripts/views/attachments.star).
    UploadAnswer = 16,
};

inline constexpr std::uint8_t kUploadMore = 0;
inline constexpr std::uint8_t kUploadPlaced = 1;
inline constexpr std::uint8_t kUploadRefused = 2;

struct FrameHeader {
    SyncVersion version;
    MsgType type = MsgType::WindowHello;
};

[[nodiscard]] store::Bytes encode_frame(const SyncVersion& ver, MsgType type, store::ByteSpan body);
void encode_frame_into(store::Bytes& out_frame, store::Bytes& scratch_inner,
                       const SyncVersion& ver, MsgType type, store::ByteSpan body);
// The frame that begins at `at`, which goes on past it. Nothing is moved: a reader of many frames drops what it has taken once.
[[nodiscard]] Status pop_frame_at(const std::vector<std::uint8_t>& rx_buf, std::size_t& at, FrameHeader& out_hdr,
                                  store::Bytes& out_body, bool& out_got);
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
