#include "host_bridge.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <string_view>
#include <vector>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define NEXUS_SANITIZER_ACTIVE 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define NEXUS_SANITIZER_ACTIVE 1
#endif
#endif

#if !defined(NEXUS_SANITIZER_ACTIVE)
namespace {

struct alignas(16) AllocHeader {
    size_t size;
    uint64_t magic;
};
static_assert(sizeof(AllocHeader) == 16, "AllocHeader must preserve 16-byte alignment");
constexpr uint64_t kMagic = 0x5556B34C0002ULL;

std::atomic<uint64_t> g_allocs{0};
std::atomic<int64_t> g_live{0};

void* tracked_alloc(size_t sz) noexcept {
    auto* raw = static_cast<AllocHeader*>(std::malloc(sz + sizeof(AllocHeader)));
    if (!raw) return nullptr;
    raw->size = sz;
    raw->magic = kMagic;
    g_allocs.fetch_add(1u, std::memory_order_relaxed);
    g_live.fetch_add(static_cast<int64_t>(sz), std::memory_order_relaxed);
    return static_cast<void*>(raw + 1);
}

void tracked_free(void* ptr) noexcept {
    if (!ptr) return;
    auto* hdr = static_cast<AllocHeader*>(ptr) - 1;
    if (hdr->magic == kMagic) {
        hdr->magic = 0;
        g_live.fetch_sub(static_cast<int64_t>(hdr->size), std::memory_order_relaxed);
        std::free(hdr);
    } else {
        std::free(ptr);
    }
}

} // namespace

void* operator new(std::size_t sz) {
    if (void* p = tracked_alloc(sz)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t sz) {
    if (void* p = tracked_alloc(sz)) return p;
    throw std::bad_alloc();
}
void* operator new(std::size_t sz, const std::nothrow_t&) noexcept { return tracked_alloc(sz); }
void* operator new[](std::size_t sz, const std::nothrow_t&) noexcept { return tracked_alloc(sz); }
void operator delete(void* ptr) noexcept { tracked_free(ptr); }
void operator delete[](void* ptr) noexcept { tracked_free(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { tracked_free(ptr); }
void operator delete[](void* ptr, std::size_t) noexcept { tracked_free(ptr); }
#endif

namespace {

using namespace nexus::fleet;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FLEET BENCH FAILED at line %d: %s\n", line, expr);
        std::abort();
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

struct Metrics {
    double p50_us = 0.0;
    double p99_us = 0.0;
    double allocs_per_call = 0.0;
    int64_t live_delta = 0;
    size_t frozen_before = 0;
    size_t frozen_after = 0;
};

[[nodiscard]] Metrics run_bench(
    const FleetHostBridge& bridge,
    std::string_view mod,
    std::string_view fn,
    std::string_view args,
    std::string_view expect,
    size_t iters) {
    std::string out;
    std::string err;
    out.reserve(4096u);
    err.reserve(1024u);
    std::vector<uint64_t> ns(iters, 0u);

    for (size_t w = 0; w < 400u; ++w) {
        CHECK(bridge.call_into(mod, fn, args, out, err));
        CHECK(out.find(expect) != std::string::npos);
    }

    const size_t fb = bridge.frozen_heap_bytes();
#if !defined(NEXUS_SANITIZER_ACTIVE)
    const uint64_t a0 = g_allocs.load(std::memory_order_relaxed);
    const int64_t l0 = g_live.load(std::memory_order_relaxed);
#endif
    for (size_t i = 0; i < iters; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        if (!bridge.call_into(mod, fn, args, out, err)) std::abort();
        const auto t1 = std::chrono::steady_clock::now();
        ns[i] = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    }
#if !defined(NEXUS_SANITIZER_ACTIVE)
    const uint64_t a1 = g_allocs.load(std::memory_order_relaxed);
    const int64_t l1 = g_live.load(std::memory_order_relaxed);
#endif
    const size_t fa = bridge.frozen_heap_bytes();

    std::sort(ns.begin(), ns.end());
    Metrics m{};
    m.p50_us = static_cast<double>(ns[iters / 2u]) / 1000.0;
    m.p99_us = static_cast<double>(ns[(iters * 99u) / 100u]) / 1000.0;
    m.frozen_before = fb;
    m.frozen_after = fa;
#if !defined(NEXUS_SANITIZER_ACTIVE)
    m.allocs_per_call = static_cast<double>(a1 - a0) / static_cast<double>(iters);
    m.live_delta = l1 - l0;
#endif
    return m;
}

} // namespace

int main() {
    FleetHostBridge bridge;
    std::string err;
    CHECK(bridge.load(NEXUS_FLEET_DIR, err));

    std::string seed_out;
    CHECK(bridge.call_into("guards.star", "walk_seed_guard_people", "[[\"person@example.com\"]]", seed_out, err));
    CHECK(bridge.call_into(
        "guards.star",
        "walk_seed_guard",
        "[\"nexus\",[{\"sha\":\"1111111\",\"author_mail\":\"person@example.com\",\"committer_mail\":\"person@example.com\",\"body\":\"clean commit\"}]]",
        seed_out,
        err));

    constexpr size_t kIters = 20000u;
    const Metrics m_guard = run_bench(
        bridge, "guards.star", "check_commits", "[\"nexus\",\"abcdef1..HEAD\"]", "\"passed\":true", kIters);
    const Metrics m_rent = run_bench(
        bridge,
        "rented.star",
        "report_rented",
        "[[{\"name\":\"aws-1\",\"provider\":\"aws\",\"provider_id\":\"i-1\",\"price\":\"2.50\",\"rented_by\":\"emma\",\"rented_at\":\"2026-12-06T00:00:00Z\",\"return_by\":\"2026-12-07T00:00:00Z\"}],1796522400000,[]]",
        "\"ok\":true",
        kIters);

    CHECK(m_guard.frozen_before == m_guard.frozen_after);
    CHECK(m_rent.frozen_before == m_rent.frozen_after);
#if !defined(NEXUS_SANITIZER_ACTIVE)
    CHECK(m_guard.allocs_per_call == 0.0);
    CHECK(m_guard.live_delta == 0);
    CHECK(m_rent.allocs_per_call == 0.0);
    CHECK(m_rent.live_delta == 0);
#endif

    std::printf(
        "[BENCH] S6 commit_guard(check_commits): iters=%zu p50=%.2f us p99=%.2f us cpp_allocs_per_call=%.2f cpp_live_delta=%lld B frozen_heap=%zu B\n",
        kIters, m_guard.p50_us, m_guard.p99_us, m_guard.allocs_per_call, static_cast<long long>(m_guard.live_delta), m_guard.frozen_after);
    std::printf(
        "[BENCH] S5 rented_spend(report_rented): iters=%zu p50=%.2f us p99=%.2f us cpp_allocs_per_call=%.2f cpp_live_delta=%lld B frozen_heap=%zu B\n",
        kIters, m_rent.p50_us, m_rent.p99_us, m_rent.allocs_per_call, static_cast<long long>(m_rent.live_delta), m_rent.frozen_after);
    return 0;
}
