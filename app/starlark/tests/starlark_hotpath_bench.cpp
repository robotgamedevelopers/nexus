#include "starlark.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <new>
#include <string>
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
constexpr uint64_t kAllocMagic = 0xA13BEEFCAFE51A2ULL;

std::atomic<uint64_t> g_cpp_alloc_calls{0};
std::atomic<uint64_t> g_cpp_free_calls{0};
std::atomic<uint64_t> g_cpp_alloc_bytes{0};
std::atomic<int64_t> g_cpp_live_bytes{0};

void* tracked_alloc(size_t sz) noexcept {
    const size_t total = sz + sizeof(AllocHeader);
    auto* raw = static_cast<AllocHeader*>(std::malloc(total));
    if (!raw) {
        return nullptr;
    }
    raw->size = sz;
    raw->magic = kAllocMagic;
    g_cpp_alloc_calls.fetch_add(1u, std::memory_order_relaxed);
    g_cpp_alloc_bytes.fetch_add(sz, std::memory_order_relaxed);
    g_cpp_live_bytes.fetch_add(static_cast<int64_t>(sz), std::memory_order_relaxed);
    return static_cast<void*>(raw + 1);
}

void tracked_free(void* ptr) noexcept {
    if (!ptr) {
        return;
    }
    auto* hdr = static_cast<AllocHeader*>(ptr) - 1;
    if (hdr->magic == kAllocMagic) {
        hdr->magic = 0;
        g_cpp_free_calls.fetch_add(1u, std::memory_order_relaxed);
        g_cpp_live_bytes.fetch_sub(static_cast<int64_t>(hdr->size), std::memory_order_relaxed);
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

using namespace nexus::starlark;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "BENCH CHECK FAILED at line %d: %s\n", line, expr);
        std::abort();
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

[[nodiscard]] std::vector<ModuleSource> load_s1_prelude() {
    std::filesystem::path pdir(NEXUS_S1_PRELUDE_DIR);
    std::vector<std::filesystem::path> files;
    for (const auto& e : std::filesystem::directory_iterator(pdir)) {
        if (e.is_regular_file() && e.path().extension() == ".star") {
            files.push_back(e.path());
        }
    }
    std::sort(files.begin(), files.end());
    std::vector<ModuleSource> out;
    for (const auto& p : files) {
        std::ifstream ifs(p, std::ios::binary);
        CHECK(ifs.is_open());
        std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        out.push_back(ModuleSource{p.filename().string(), std::move(content)});
    }
    return out;
}

struct BenchMetrics {
    double p50_us = 0.0;
    double p99_us = 0.0;
    double allocs_per_call = 0.0;
    int64_t live_bytes_delta = 0;
    size_t frozen_heap_before = 0;
    size_t frozen_heap_after = 0;
};

[[nodiscard]] BenchMetrics run_frozen_call_bench(
    const StarlarkHost& host,
    std::string_view mod,
    std::string_view fn,
    std::string_view args_json,
    std::string_view expected_substr,
    size_t iters) {
    std::string out_json;
    std::string err_json;
    out_json.reserve(4096u);
    err_json.reserve(1024u);

    std::vector<uint64_t> samples_ns(iters, 0u);

    // Warmup
    for (size_t w = 0; w < 500u; ++w) {
        CHECK(host.call_into(mod, fn, args_json, out_json, err_json));
        CHECK(out_json.find(expected_substr) != std::string::npos);
    }

    const auto snap_before = host.live_bundle();
    CHECK(snap_before != nullptr);
    const size_t frozen_before = snap_before->frozen_heap_bytes();

#if !defined(NEXUS_SANITIZER_ACTIVE)
    const uint64_t allocs_start = g_cpp_alloc_calls.load(std::memory_order_relaxed);
    const int64_t live_start = g_cpp_live_bytes.load(std::memory_order_relaxed);
#endif

    for (size_t i = 0; i < iters; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        const bool ok = host.call_into(mod, fn, args_json, out_json, err_json);
        const auto t1 = std::chrono::steady_clock::now();
        if (!ok) {
            std::abort();
        }
        samples_ns[i] = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    }

#if !defined(NEXUS_SANITIZER_ACTIVE)
    const uint64_t allocs_end = g_cpp_alloc_calls.load(std::memory_order_relaxed);
    const int64_t live_end = g_cpp_live_bytes.load(std::memory_order_relaxed);
#endif

    const auto snap_after = host.live_bundle();
    CHECK(snap_after != nullptr);
    const size_t frozen_after = snap_after->frozen_heap_bytes();

    std::sort(samples_ns.begin(), samples_ns.end());
    BenchMetrics m{};
    m.p50_us = static_cast<double>(samples_ns[iters / 2u]) / 1000.0;
    m.p99_us = static_cast<double>(samples_ns[(iters * 99u) / 100u]) / 1000.0;
    m.frozen_heap_before = frozen_before;
    m.frozen_heap_after = frozen_after;
#if !defined(NEXUS_SANITIZER_ACTIVE)
    m.allocs_per_call = static_cast<double>(allocs_end - allocs_start) / static_cast<double>(iters);
    m.live_bytes_delta = live_end - live_start;
#endif
    return m;
}

} // namespace

int main() {
    CapabilityHost cap_host;
    StarlarkHost host(cap_host);
    auto mods = load_s1_prelude();
    mods.push_back(ModuleSource{
        "hot.star",
        "load(\"schema.star\", \"define_schema\", \"field_spec\", \"validate_record\")\n"
        "CARD_SCHEMA = define_schema(\"bench.card\", {\n"
        "    \"id\": field_spec(\"str\"),\n"
        "    \"priority\": field_spec(\"int\", False, 5),\n"
        "    \"active\": field_spec(\"bool\", False, True),\n"
        "}, version = 1)\n"
        "def eval_gate(x, lo, hi):\n"
        "    if x < lo:\n"
        "        return lo\n"
        "    if x > hi:\n"
        "        return hi\n"
        "    return x\n"
        "def eval_schema(rec):\n"
        "    return validate_record(CARD_SCHEMA, rec)\n"
        "def test_hot():\n"
        "    if eval_gate(15, 0, 10) != 10:\n"
        "        fail(\"gate\")\n"});
    CHECK(host.load_modules(mods).ok);

    constexpr size_t kIters = 20000u;
    const BenchMetrics m_clamp = run_frozen_call_bench(
        host, "hot.star", "eval_gate", "[42, 0, 100]", "42", kIters);
    const BenchMetrics m_schema = run_frozen_call_bench(
        host, "hot.star", "eval_schema", "[{\"id\":\"c-101\",\"priority\":3}]", "\"ok\":true", kIters);

    // Verify frozen heap never grows across 40,000 invocations and zero C++ steady-state leaks.
    CHECK(m_clamp.frozen_heap_before == m_clamp.frozen_heap_after);
    CHECK(m_schema.frozen_heap_before == m_schema.frozen_heap_after);
#if !defined(NEXUS_SANITIZER_ACTIVE)
    CHECK(m_clamp.allocs_per_call == 0.0);
    CHECK(m_clamp.live_bytes_delta == 0);
    CHECK(m_schema.allocs_per_call == 0.0);
    CHECK(m_schema.live_bytes_delta == 0);
#endif

    std::printf(
        "[BENCH] A13 frozen_call(eval_gate): iters=%zu p50=%.2f us p99=%.2f us cpp_allocs_per_call=%.2f cpp_live_delta=%lld B frozen_heap=%zu B\n",
        kIters,
        m_clamp.p50_us,
        m_clamp.p99_us,
        m_clamp.allocs_per_call,
        static_cast<long long>(m_clamp.live_bytes_delta),
        m_clamp.frozen_heap_after);
    std::printf(
        "[BENCH] A13 frozen_call(eval_schema): iters=%zu p50=%.2f us p99=%.2f us cpp_allocs_per_call=%.2f cpp_live_delta=%lld B frozen_heap=%zu B\n",
        kIters,
        m_schema.p50_us,
        m_schema.p99_us,
        m_schema.allocs_per_call,
        static_cast<long long>(m_schema.live_bytes_delta),
        m_schema.frozen_heap_after);
    return 0;
}
