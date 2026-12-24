// Rocketnet hot-path latency & zero-allocation certification for Engine Layer A4 (app/users/).
// Hooks global operator new/delete (when unsanitized) and verifies 0 steady-state heap allocations
// across A4 SeatCapabilityGate::granted, is_privileged_group, is_safe_unpriv_uid, and is_valid_unix_slug.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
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

#include "check.h"
#include "users.h"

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

int main(int argc, char** argv) {
    using namespace nexus::app::users;
    using Clock = std::chrono::steady_clock;

    std::size_t iters = 1000000;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            iters = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
        }
    }

    SeatSpec admin;
    admin.ai_name = "rowan";
    admin.owner_user = "glenn";
    admin.owner_uid = 501;
    admin.owner_home = "/Users/person";
    admin.home_dir = "/Volumes/nova/ai/rowan";
    admin.tmp_dir = "/Volumes/nova/tmp/rowan";

    SeatSpec emma;
    emma.ai_name = "emma";
    emma.unix_slug = "emma";
    emma.owner_user = "glenn";
    emma.owner_uid = 501;
    emma.owner_home = "/Users/person";
    emma.home_dir = "/Volumes/nova/ai/emma";
    emma.tmp_dir = "/Volumes/nova/tmp/emma";

    SeatSpec stella;
    stella.ai_name = "stella";
    stella.unix_slug = "stella";
    stella.owner_user = "patrick";
    stella.owner_uid = 502;
    stella.owner_home = "/Users/person2";
    stella.home_dir = "/Volumes/nova/ai/stella";
    stella.tmp_dir = "/Volumes/nova/tmp/stella";

    const RosterPlan roster = plan_roster({admin, emma, stella});
    CHECK(roster.ok());

    SeatCapabilityGate gate;
    const Status gs = gate.configure(roster, {
        {"emma", "bus.send"},
        {"emma", "ssh.run"},
        {"emma", "cairn.write"},
        {"stella", "bus.send"},
        {"stella", "sprint.claim"},
    });
    CHECK(gs.ok);

    const std::string long_group = "unprivileged_custom_group_with_more_than_32_characters";
    const std::string slug = "emma";

    constexpr std::size_t kBatch = 64;
    const std::size_t batches = std::max<std::size_t>(100, iters / kBatch);
    std::vector<double> samples_ns(batches, 0.0);

    // Warmup
    volatile std::uint64_t sink = 0;
    for (std::size_t w = 0; w < 1024; ++w) {
        sink += gate.granted("emma", "ssh.run") ? 1u : 0u;
    }

    sink = 0;
    ThreadAllocScope::reset();
    std::uint64_t allocs_during = 0;
    std::uint64_t bytes_during = 0;
    {
        ThreadAllocScope scope;
        for (std::size_t b = 0; b < batches; ++b) {
            const auto t0 = Clock::now();
            for (std::size_t j = 0; j < kBatch; ++j) {
                const bool g1 = gate.granted("emma", "ssh.run");
                const bool g2 = gate.granted("emma", "jobs.unwalled");
                const bool g3 = gate.granted("rowan", "jobs.unwalled");
                const bool g4 = is_privileged_group(long_group);
                const bool g5 = is_safe_unpriv_uid(452, 501);
                const bool g6 = is_valid_unix_slug(slug);
                sink += static_cast<std::uint64_t>(g1) + static_cast<std::uint64_t>(!g2) +
                        static_cast<std::uint64_t>(g3) + static_cast<std::uint64_t>(!g4) +
                        static_cast<std::uint64_t>(g5) + static_cast<std::uint64_t>(g6);
            }
            const auto t1 = Clock::now();
            const double ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / static_cast<double>(kBatch);
            samples_ns[b] = ns;
        }
        allocs_during = tl_alloc_count;
        bytes_during = tl_alloc_bytes;
    }

    std::sort(samples_ns.begin(), samples_ns.end());
    const double p50 = samples_ns[samples_ns.size() * 50 / 100];
    const double p99 = samples_ns[samples_ns.size() * 99 / 100];
    const double p999 = samples_ns[samples_ns.size() * 999 / 1000];

    CHECK(sink == batches * kBatch * 6u);
    if (!kSanitizedBuild) {
        CHECK_DETAIL(allocs_during == 0 && bytes_during == 0,
                     "expected 0 steady-state heap allocations in A4 capability check, got " +
                         std::to_string(allocs_during));
    }

    std::printf("A4_CAP_BENCH ops=%llu p50_ns=%.2f p99_ns=%.2f p999_ns=%.2f allocs=%llu bytes=%llu sanitized=%d\n",
                static_cast<unsigned long long>(batches * kBatch),
                p50, p99, p999,
                static_cast<unsigned long long>(allocs_during),
                static_cast<unsigned long long>(bytes_during),
                kSanitizedBuild ? 1 : 0);
    return wall_check::finish("app_users_bench");
}
