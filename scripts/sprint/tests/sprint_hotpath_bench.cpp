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
constexpr uint64_t kMagic = 0x5758B34C0003ULL;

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

using namespace nexus::sprint;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "SPRINT BENCH FAILED at line %d: %s\n", line, expr);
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
    const SprintHostBridge& bridge,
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
    SprintHostBridge bridge;
    std::string err;
    CHECK(bridge.load(NEXUS_SPRINT_REPO_ROOT, err));

    const std::string base_sha = "1111111111111111111111111111111111111111";
    CHECK(bridge.set_stream_base("s1", base_sha));
    CHECK(bridge.set_bus_session("emma", "sess-coord"));
    CHECK(bridge.set_bus_session("w1", "sess-w1"));

    std::string res;
    CHECK(bridge.call_into("scripts/sprint/mcp_verbs.star", "dispatch", "[\"hook\",{\"role\":\"coordinator\"},\"emma\",1]", res, err));
    CHECK(bridge.call_into("scripts/sprint/mcp_verbs.star", "dispatch", "[\"identity\",{\"name\":\"Emma\",\"email\":\"emma@example.com\",\"reason\":\"init\"},\"emma\",2]", res, err));
    CHECK(bridge.call_into("scripts/sprint/mcp_verbs.star", "dispatch", "[\"hook\",{\"role\":\"worker\"},\"w1\",3]", res, err));
    CHECK(bridge.call_into("scripts/sprint/mcp_verbs.star", "dispatch", "[\"stream add\",{\"stream\":\"s1\",\"repo\":\"mas-bandwidth/nexus\",\"base_sha\":\"" + base_sha + "\"},\"emma\",4]", res, err));
    CHECK(bridge.call_into("scripts/sprint/mcp_verbs.star", "dispatch", "[\"add\",{\"stream\":\"s1\",\"card\":\"c1\",\"paths\":[\"scripts/sprint/a.star\"],\"done_when\":[\"ok\"]},\"emma\",5]", res, err));
    CHECK(bridge.call_into("scripts/sprint/card_machine.star", "deal_card", "[\"c1\",\"w1\",\"work\",10]", res, err));

    constexpr size_t kIters = 20000u;
    const Metrics m_next = run_bench(
        bridge, "scripts/sprint/mcp_verbs.star", "verb_next", "[\"w1\"]", "\"action\":\"take\"", kIters);

    // Benchmark sprint.land guard evaluation on an active card (hot coordinator gate check)
    const Metrics m_land = run_bench(
        bridge,
        "scripts/sprint/card_machine.star",
        "land_card",
        "[\"c1\",\"emma\",true,\"2222222222222222222222222222222222222222\",\"check\",20]",
        "\"ok\":false",
        kIters);

    CHECK(m_next.frozen_before == m_next.frozen_after);
    CHECK(m_land.frozen_before == m_land.frozen_after);
#if !defined(NEXUS_SANITIZER_ACTIVE)
    CHECK(m_next.allocs_per_call == 0.0);
    CHECK(m_next.live_delta == 0);
    CHECK(m_land.allocs_per_call == 0.0);
    CHECK(m_land.live_delta == 0);
#endif

    std::printf(
        "[BENCH] S7 sprint.next(verb_next): iters=%zu p50=%.2f us p99=%.2f us cpp_allocs_per_call=%.2f cpp_live_delta=%lld B frozen_heap=%zu B\n",
        kIters, m_next.p50_us, m_next.p99_us, m_next.allocs_per_call, static_cast<long long>(m_next.live_delta), m_next.frozen_after);
    std::printf(
        "[BENCH] S7 sprint.land(land_card): iters=%zu p50=%.2f us p99=%.2f us cpp_allocs_per_call=%.2f cpp_live_delta=%lld B frozen_heap=%zu B\n",
        kIters, m_land.p50_us, m_land.p99_us, m_land.allocs_per_call, static_cast<long long>(m_land.live_delta), m_land.frozen_after);
    return 0;
}
