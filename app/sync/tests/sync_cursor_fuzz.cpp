// LibFuzzer + standalone smoke target for Engine Layer A10 SessionCursorEngine & R243/R245 codecs.
// Fuzzes decode_session_cursor_record, decode_synced_transcript, SessionCursorEngine::restore_handover,
// corrupted A2 Store wait records in SessionCursorEngine::open, and compute_knight_rider_cap.
#include "sync.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

namespace {

void fuzz_one(const std::uint8_t* data, std::size_t size) {
    if (size > 8192) return;
    const store_ns::ByteSpan sp(data, size);

    sync_ns::SessionCursorRecord crec;
    (void)sync_ns::decode_session_cursor_record(sp, crec);

    sync_ns::SessionAgentsRecord arec;
    (void)sync_ns::decode_session_agents_record(sp, arec);

    std::uint64_t sid = 0, tid = 0;
    std::vector<sync_ns::SyncedTranscriptEntry> entries;
    (void)sync_ns::decode_synced_transcript(sp, sid, tid, entries);

    if (size >= 8) {
        std::uint32_t agents = 0;
        float row_w = 0.0f;
        std::memcpy(&agents, data, 4);
        std::memcpy(&row_w, data + 4, 4);
        const auto cap = sync_ns::compute_knight_rider_cap(agents, row_w);
        if (cap.rendered_lamps > cap.requested_agents) std::abort();
    }

    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    if (!store_ns::Store::open(fs, "cfuzz", store_ns::OpenOptions{}, store).is_ok()) return;

    sync_ns::SessionCursorEngine eng(*store);
    (void)eng.restore_handover(sp);

    // Also test corrupt persisted records in kKindSessionWaits
    static const char* const kPrefixes[] = {"meta/primary/emma", "sess/1", "wake/w1", "own/o1", "ssh/j1"};
    const char* key = kPrefixes[size % 5];
    (void)store->transact([&](store_ns::Transaction& tx) { return tx.put(sync_ns::kKindSessionWaits, key, store_ns::Bytes(sp.begin(), sp.end())); });
    (void)eng.open(size % 2 == 0);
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
    static const std::uint8_t c1[] = {1, 1,0,0,0,0,0,0,0, 4,0,0,0,'e','m','m','a', 2, 5,0,0,0, 0};
    static const std::uint8_t c2[] = {1, 1,0,0,0,0,0,0,0, 1,0,0,0,0,0,0,0, 0xff,0xff,0xff,0xff};
    fuzz_one(c1, sizeof(c1));
    fuzz_one(c2, sizeof(c2));
    // Minimized LibFuzzer+UBSan crash input (float-to-uint32 overflow in compute_knight_rider_cap).
    static const std::uint8_t c3[] = {0x5b, 0x89, 0x70, 0x51, 0xa6, 0x07, 0x08, 0x5b};
    fuzz_one(c3, sizeof(c3));
    fuzz_one(nullptr, 0);
    return 0;
}
#endif
