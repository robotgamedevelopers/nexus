// Rocketnet hot-path latency & zero-allocation certification for Engine Layer A10 (app/sync/).
// Hooks global operator new/delete (when unsanitized) and verifies 0 steady-state heap allocations
// across per-delta A10 sync frame encode -> channel transport -> WindowSync::tick() (CRC32C +
// DeltaBatch apply) + replicated cursor evaluation (R239) + R243 transcript seal check + R245
// Knight Rider <= 1/2 width cap evaluation.
#include "wire.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <malloc.h>
#endif

namespace {

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kSanitizedBuild = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
constexpr bool kSanitizedBuild = true;
#else
constexpr bool kSanitizedBuild = false;
#endif
#else
constexpr bool kSanitizedBuild = false;
#endif

thread_local int tl_alloc_depth = 0;
thread_local std::uint64_t tl_alloc_count = 0;
thread_local std::uint64_t tl_alloc_bytes = 0;

struct ThreadAllocScope {
    ThreadAllocScope() noexcept { ++tl_alloc_depth; }
    ~ThreadAllocScope() noexcept { --tl_alloc_depth; }
    static void reset() noexcept {
        tl_alloc_count = 0;
        tl_alloc_bytes = 0;
    }
};

}  // namespace

#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#if defined(__has_feature)
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer) && !__has_feature(memory_sanitizer)
#define NEXUS_HOOK_OPERATOR_NEW 1
#endif
#else
#define NEXUS_HOOK_OPERATOR_NEW 1
#endif
#endif

#if defined(NEXUS_HOOK_OPERATOR_NEW)
namespace {

void* hooked_malloc(std::size_t size) {
    if (tl_alloc_depth > 0) {
        ++tl_alloc_count;
        tl_alloc_bytes += size;
    }
    void* p = std::malloc(size == 0 ? 1 : size);
    if (!p) throw std::bad_alloc();
    return p;
}

void* hooked_malloc_nothrow(std::size_t size) noexcept {
    if (tl_alloc_depth > 0) {
        ++tl_alloc_count;
        tl_alloc_bytes += size;
    }
    return std::malloc(size == 0 ? 1 : size);
}

void* hooked_aligned_malloc(std::size_t size, std::align_val_t align) {
    std::size_t a = static_cast<std::size_t>(align);
    if (a < sizeof(void*)) a = sizeof(void*);
    if (tl_alloc_depth > 0) {
        ++tl_alloc_count;
        tl_alloc_bytes += size;
    }
#if defined(_WIN32)
    void* p = _aligned_malloc(size == 0 ? 1 : size, a);
    if (!p) throw std::bad_alloc();
    return p;
#else
    void* p = nullptr;
    if (::posix_memalign(&p, a, size == 0 ? 1 : size) != 0) throw std::bad_alloc();
    return p;
#endif
}

}  // namespace

void* operator new(std::size_t size) { return hooked_malloc(size); }
void* operator new[](std::size_t size) { return hooked_malloc(size); }
void* operator new(std::size_t size, const std::nothrow_t&) noexcept { return hooked_malloc_nothrow(size); }
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept { return hooked_malloc_nothrow(size); }
void* operator new(std::size_t size, std::align_val_t align) { return hooked_aligned_malloc(size, align); }
void* operator new[](std::size_t size, std::align_val_t align) { return hooked_aligned_malloc(size, align); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept {
#if defined(_WIN32)
    _aligned_free(p);
#else
    std::free(p);
#endif
}
void operator delete[](void* p, std::align_val_t) noexcept {
#if defined(_WIN32)
    _aligned_free(p);
#else
    std::free(p);
#endif
}
void operator delete(void* p, std::size_t, std::align_val_t align) noexcept { ::operator delete(p, align); }
void operator delete[](void* p, std::size_t, std::align_val_t align) noexcept { ::operator delete[](p, align); }
#endif

namespace {

namespace sync_ns = nexus::app::sync;
namespace store_ns = nexus::app::store;

void append_u16(store_ns::Bytes& b, std::uint16_t v) {
    b.push_back(static_cast<std::uint8_t>(v & 0xffu));
    b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xffu));
}
void append_u32(store_ns::Bytes& b, std::uint32_t v) {
    b.push_back(static_cast<std::uint8_t>(v & 0xffu));
    b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xffu));
    b.push_back(static_cast<std::uint8_t>((v >> 16) & 0xffu));
    b.push_back(static_cast<std::uint8_t>((v >> 24) & 0xffu));
}
void append_u64(store_ns::Bytes& b, std::uint64_t v) {
    append_u32(b, static_cast<std::uint32_t>(v & 0xffffffffULL));
    append_u32(b, static_cast<std::uint32_t>(v >> 32));
}
void append_str(store_ns::Bytes& b, std::string_view s) {
    append_u32(b, static_cast<std::uint32_t>(s.size()));
    b.insert(b.end(), s.begin(), s.end());
}

// Reusable bounded arena building a 2-event DeltaBatch (session_cursor + session_transcript) with 0 allocs.
void build_delta_into(store_ns::Bytes& delta_body,
                      std::uint64_t prev_seq,
                      std::uint64_t tx_seq,
                      std::uint32_t active_agents,
                      const store_ns::Bytes& cursor_val_template,
                      const store_ns::Bytes& transcript_val) {
    delta_body.clear();
    append_u64(delta_body, prev_seq);
    append_u64(delta_body, tx_seq);
    append_u32(delta_body, 2u);  // 2 events: cursor update + sealed transcript update

    // Event 1: Put session_cursor/1
    delta_body.push_back(static_cast<std::uint8_t>(store_ns::HistoryOp::Put));
    append_str(delta_body, sync_ns::kKindSessionCursor);
    append_str(delta_body, "1");
    append_u64(delta_body, tx_seq);
    append_u16(delta_body, 1);
    append_u16(delta_body, 0);
    append_u16(delta_body, 1);
    append_u32(delta_body, static_cast<std::uint32_t>(cursor_val_template.size()));
    const std::size_t cstart = delta_body.size();
    delta_body.insert(delta_body.end(), cursor_val_template.begin(), cursor_val_template.end());
    // Patch active_agents in-place inside encoded SessionCursorRecord (offset 1+8+4+4+1 = 18 for "emma")
    delta_body[cstart + 18] = static_cast<std::uint8_t>(active_agents & 0xffu);

    // Event 2: Put session_transcript/1
    delta_body.push_back(static_cast<std::uint8_t>(store_ns::HistoryOp::Put));
    append_str(delta_body, sync_ns::kKindSessionTranscript);
    append_str(delta_body, "1");
    append_u64(delta_body, tx_seq);
    append_u16(delta_body, 1);
    append_u16(delta_body, 0);
    append_u16(delta_body, 1);
    append_u32(delta_body, static_cast<std::uint32_t>(transcript_val.size()));
    delta_body.insert(delta_body.end(), transcript_val.begin(), transcript_val.end());
}

}  // namespace

int main(int argc, char** argv) {
    using SteadyClock = std::chrono::steady_clock;

    std::size_t iters = 500000;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            iters = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
        }
    }

    // Bootstrap initial snapshot via ServerSync -> WindowSync so keys exist in WindowSync replica.
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    if (!store_ns::Store::open(fs, "bench", store_ns::OpenOptions{}, store).is_ok()) std::abort();

    sync_ns::MemoryChannelPair channels;
    sync_ns::ServerSync srv(*store, channels.server_side());
    if (!srv.start().is_ok()) std::abort();

    sync_ns::SessionCursorEngine cursor_eng(*store);
    if (!cursor_eng.open(false).is_ok()) std::abort();
    if (!cursor_eng.register_session("emma", 1, true).is_ok()) std::abort();

    sync_ns::SessionActivityInputs sin;
    sin.session_id = 1;
    sin.ai = "emma";
    sin.open_turn = true;
    sin.child_agents = 3;
    if (!cursor_eng.set_session_state(sin).is_ok()) std::abort();

    sync_ns::SessionTranscriptSequencer seq_eng(*store);
    if (!seq_eng.append_streaming_ai(1, 1, "initial streaming chunk ").is_ok()) std::abort();
    if (!seq_eng.seal_growing_text_before_command(1, "/status ok").is_ok()) std::abort();
    if (!seq_eng.append_streaming_ai(1, 1, "resumed continuation").is_ok()) std::abort();

    sync_ns::WindowSync win(channels.window_side());
    for (int r = 0; r < 6; ++r) {
        if (!win.tick().is_ok()) std::abort();
        if (!srv.tick().is_ok()) std::abort();
        if (!win.tick().is_ok()) std::abort();
    }
    srv.stop();

    const sync_ns::SessionCursorRecord base_rec{1, "emma", sync_ns::Activity::Working, 4, false};
    const store_ns::Bytes cursor_template = sync_ns::encode_session_cursor_record(base_rec);
    const store_ns::Bytes transcript_val = sync_ns::encode_synced_transcript(1, 1, seq_eng.entries_for(1));

    store_ns::Bytes delta_body;
    store_ns::Bytes frame_inner;
    store_ns::Bytes frame_wire;
    delta_body.reserve(1024);
    frame_inner.reserve(1024);
    frame_wire.reserve(1024);

    std::uint64_t cur_seq = win.applied_seq();
    const sync_ns::SyncVersion ver{};

    // Warmup 64 deltas so all internal scratch capacities settle.
    for (std::uint32_t w = 0; w < 64; ++w) {
        build_delta_into(delta_body, cur_seq, cur_seq + 1, 1u + (w % 12u), cursor_template, transcript_val);
        sync_ns::wire::encode_frame_into(frame_wire, frame_inner, ver, sync_ns::wire::MsgType::DeltaBatch, delta_body);
        if (!channels.server_side().send(sync_ns::kChannelState, frame_wire.data(), frame_wire.size()).is_ok()) {
            std::abort();
        }
        if (!win.tick().is_ok()) std::abort();
        ++cur_seq;
    }

    constexpr std::size_t kBatch = 32;
    const std::size_t batches = std::max<std::size_t>(100, iters / kBatch);
    std::vector<double> samples_ns(batches, 0.0);
    volatile std::uint64_t sink = 0;

    ThreadAllocScope::reset();
    std::uint64_t allocs_during = 0;
    std::uint64_t bytes_during = 0;
    {
        ThreadAllocScope scope;
        for (std::size_t b = 0; b < batches; ++b) {
            const auto t0 = SteadyClock::now();
            for (std::size_t j = 0; j < kBatch; ++j) {
                const std::uint32_t agents = static_cast<std::uint32_t>(1u + ((b + j) % 16u));
                build_delta_into(delta_body, cur_seq, cur_seq + 1, agents, cursor_template, transcript_val);
                sync_ns::wire::encode_frame_into(
                    frame_wire, frame_inner, ver, sync_ns::wire::MsgType::DeltaBatch, delta_body);
                const auto ss =
                    channels.server_side().send(sync_ns::kChannelState, frame_wire.data(), frame_wire.size());
                const auto ts = win.tick();

                // Evaluate R239 cursor + R245 <= 1/2 width cap + R243 sealed transcript + server cursor_for
                sync_ns::CursorState cstate = sync_ns::CursorState::None;
                const auto cap = sync_ns::replicated_knight_rider_cap(
                    win, 1, sync_ns::LinkPhase::Connected, 0, 240.0f, &cstate);
                std::uint32_t ecnt = 0;
                const bool r243_ok = sync_ns::verify_replicated_r243_sealed(win, 1, &ecnt);
                const auto srv_cs = cursor_eng.cursor_for(1, sync_ns::LinkPhase::Connected, 0);

                sink += static_cast<std::uint64_t>(ss.is_ok()) + static_cast<std::uint64_t>(ts.is_ok()) +
                        static_cast<std::uint64_t>(sync_ns::cursor_look(cstate) == sync_ns::CursorLook::Pulse) +
                        static_cast<std::uint64_t>(cap.rendered_lamps >= 1) +
                        static_cast<std::uint64_t>(r243_ok && ecnt == 3u) +
                        static_cast<std::uint64_t>(sync_ns::cursor_look(srv_cs) == sync_ns::CursorLook::Pulse);
                ++cur_seq;
            }
            const auto t1 = SteadyClock::now();
            samples_ns[b] =
                std::chrono::duration<double, std::nano>(t1 - t0).count() / static_cast<double>(kBatch);
        }
        allocs_during = tl_alloc_count;
        bytes_during = tl_alloc_bytes;
    }

    std::sort(samples_ns.begin(), samples_ns.end());
    const double p50 = samples_ns[samples_ns.size() * 50 / 100];
    const double p99 = samples_ns[samples_ns.size() * 99 / 100];
    const double p999 = samples_ns[samples_ns.size() * 999 / 1000];

    if (sink != batches * kBatch * 6u) {
        std::fprintf(stderr, "sync_bench: invariant sink mismatch (%llu != %llu)\n",
                     static_cast<unsigned long long>(sink),
                     static_cast<unsigned long long>(batches * kBatch * 6u));
        return 1;
    }
    if (!kSanitizedBuild && (allocs_during != 0 || bytes_during != 0)) {
        std::fprintf(stderr, "sync_bench: expected 0 steady-state heap allocations, got %llu (%llu bytes)\n",
                     static_cast<unsigned long long>(allocs_during),
                     static_cast<unsigned long long>(bytes_during));
        return 1;
    }

    (void)store->close();
    std::printf("A10_SYNC_DELTA_BENCH deltas=%llu p50_ns=%.2f p99_ns=%.2f p999_ns=%.2f allocs=%llu bytes=%llu sanitized=%d\n",
                static_cast<unsigned long long>(batches * kBatch),
                p50, p99, p999,
                static_cast<unsigned long long>(allocs_during),
                static_cast<unsigned long long>(bytes_during),
                kSanitizedBuild ? 1 : 0);
    return 0;
}
