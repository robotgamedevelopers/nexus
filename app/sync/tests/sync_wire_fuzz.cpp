// LibFuzzer + standalone smoke target for Engine Layer A10 wire & channel parsers (app/sync/).
// Fuzzes wire::pop_frame, wire::decode_window_handover, ServerSync::restore_handover, and
// untrusted frame injection (both raw fuzzed bytes and valid-CRC wrapped frames) into ServerSync & WindowSync.
#include "wire.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

namespace {

void fuzz_one(const std::uint8_t* data, std::size_t size) {
    if (size > 16384) return;
    const store_ns::ByteSpan span(data, size);

    // 1. Raw pop_frame & decode_window_handover
    {
        std::vector<std::uint8_t> rx(data, data + size);
        sync_ns::wire::FrameHeader hdr;
        store_ns::Bytes body;
        bool got = false;
        (void)sync_ns::wire::pop_frame(rx, hdr, body, got);
    }
    {
        sync_ns::SyncVersion ver;
        std::string cid;
        std::uint64_t aseq = 0, ncmd = 0;
        std::map<std::string, store_ns::SchemaVersion> kinds;
        std::map<store_ns::RecordKey, store_ns::Record> recs;
        std::vector<sync_ns::SyncCommand> cmds;
        std::map<std::string, store_ns::Bytes> blobs;
        (void)sync_ns::wire::decode_window_handover(
            span, sync_ns::SyncVersion{}, ver, cid, aseq, ncmd, kinds, recs, cmds, blobs);
    }

    // 2. Valid-CRC wrapped frame injection into WindowSync & ServerSync so message body parsers
    //    (DeltaBatch, SnapshotBegin/Chunk/End, BlobChunk, SyncError, WindowHello, Command) are reached!
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    if (!store_ns::Store::open(fs, "fuzz", store_ns::OpenOptions{}, store).is_ok()) return;

    sync_ns::MemoryChannelPair ch;
    sync_ns::ServerSync srv(*store, ch.server_side());
    (void)srv.restore_handover(span);
    if (!srv.start().is_ok()) return;
    sync_ns::WindowSync win(ch.window_side());
    (void)win.restore_handover(span);

    if (size >= 1) {
        const auto mtype = static_cast<sync_ns::wire::MsgType>(1 + (data[0] % 12));
        const store_ns::ByteSpan body(data + 1, size - 1);
        const store_ns::Bytes valid_frame = sync_ns::wire::encode_frame(sync_ns::SyncVersion{}, mtype, body);
        ch.inject_server_to_window(sync_ns::kChannelState, valid_frame);
        ch.inject_window_to_server(sync_ns::kChannelState, valid_frame);
        ch.inject_window_to_server(sync_ns::kChannelCmd, valid_frame);
        (void)win.tick();
        (void)srv.tick();
    }
    srv.stop();
    (void)store->close();
}

}  // namespace

#if defined(NEXUS_LIBFUZZER)
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    fuzz_one(data, size);
    return 0;
}
#else
int main() {
    static const std::uint8_t s1[] = {6, 0,0,0,0,0,0,0,0, 1,0,0,0,0,0,0,0, 0xff,0xff,0xff,0xff};  // Huge ev_count DeltaBatch!
    static const std::uint8_t s2[] = {11, 1,0,0,0,'b', 0xff,0xff,0xff,0x7f,0,0,0,0, 0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0};
    static const std::uint8_t s3[] = {12, 0xff,0xff,0xff,0xff, 2,0,0,0,'h','i'};  // Out-of-range SyncError code!
    fuzz_one(s1, sizeof(s1));
    fuzz_one(s2, sizeof(s2));
    fuzz_one(s3, sizeof(s3));
    fuzz_one(nullptr, 0);
    return 0;
}
#endif
