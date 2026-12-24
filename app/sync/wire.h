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
    // Wire 2.3, older entries on request (transcript_log.h), all on sync.state:
    // server -> window, between a snapshot's begin and its end: count, then session_id and the first entry
    // position the snapshot holds, for each session whose older entries were left out.
    HistoryFloors = 17,
    // window -> server: client_id, session_id, before. The entries just before that position.
    HistoryRequest = 18,
    // server -> window: the store sequence it stands at (the window's position, for the stream is brought up to
    // it first), session_id, before (as asked), first, count, then key, version, schema and value of each entry
    // record in first..before-1 its view shows. An empty page with first = before: there is nothing to give.
    HistoryPage = 19,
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
// What a frame's length counts before its body: the version and the type.
inline constexpr std::size_t kFrameHeadBytes = 19;
// The type of a whole frame encode_frame made.
MsgType frame_type(const store::Bytes& frame);
// Takes frames off the front of a receive buffer, one after another, and closes the gap once, when it goes out of scope:
// a buffer of many small frames costs one move, not one a frame. The buffer may be cleared under it, no more.
class FrameTaker {
public:
    explicit FrameTaker(std::vector<std::uint8_t>& rx_buf) : buf_(rx_buf) {}
    FrameTaker(const FrameTaker&) = delete;
    FrameTaker& operator=(const FrameTaker&) = delete;
    ~FrameTaker();
    [[nodiscard]] Status next(FrameHeader& out_hdr, store::Bytes& out_body, bool& out_got);

private:
    std::vector<std::uint8_t>& buf_;
    std::size_t head_ = 0;
};
// The buffer begins with a whole frame, or with what can never be one.
bool holds_frame(const std::vector<std::uint8_t>& rx_buf);
[[nodiscard]] Status pop_frame(std::vector<std::uint8_t>& rx_buf, FrameHeader& out_hdr, store::Bytes& out_body, bool& out_got);

void write_version(store::Writer& w, const SyncVersion& v);
bool read_version(store::Reader& r, SyncVersion& v);

store::Bytes encode_window_handover(const SyncVersion& ver, const std::string& client_id, std::uint64_t applied_seq,
                                    std::uint64_t next_cmd_seq, const std::map<std::string, store::SchemaVersion>& kinds,
                                    const std::map<store::RecordKey, store::Record>& records,
                                    const std::vector<SyncCommand>& pending_cmds,
                                    const std::map<std::string, store::Bytes>& blobs,
                                    std::uint64_t client_epoch = 0,
                                    const std::map<std::uint64_t, std::uint64_t>& history_first = {});
[[nodiscard]] Status decode_window_handover(store::ByteSpan data, const SyncVersion& expected_local, SyncVersion& out_ver,
                              std::string& out_client_id, std::uint64_t& out_applied_seq,
                              std::uint64_t& out_next_cmd_seq, std::map<std::string, store::SchemaVersion>& out_kinds,
                              std::map<store::RecordKey, store::Record>& out_records,
                              std::vector<SyncCommand>& out_pending_cmds,
                              std::map<std::string, store::Bytes>& out_blobs,
                              std::uint64_t* out_client_epoch = nullptr,
                              std::map<std::uint64_t, std::uint64_t>* out_history_first = nullptr);

}  // namespace nexus::app::sync::wire
