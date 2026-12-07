// Rocketnet hot-path latency & zero-allocation certification for Engine Layer A6 (app/jobs/).
// Hooks global operator new/delete (when unsanitized) and verifies 0 steady-state heap allocations
// across ReservePool::check_slot and steady-state ReservePool::execute(status + idempotent acquire).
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

#include "check.h"
#include "jobs/jobs.h"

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
class AdminCaps final : public nexus::app::jobs::CapabilityChecker {
public:
    bool granted(const std::string& p, const std::string& c) const override {
        return p == "rowan" && c == "reserve.set";
    }
};
}  // namespace

int main(int argc, char** argv) {
    using namespace nexus::app::jobs;
    using SteadyClock = std::chrono::steady_clock;

    std::size_t iters = 1000000;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            iters = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
        }
    }

    ManualClock clk(1700000000);
    AuditLog audit(clk);
    AdminCaps caps;
    ReservePool pool(clk, audit, nullptr, &caps);
    CHECK_OK(pool.load());

    ReserveReply reply;
    {
        ReserveRequest set_req;
        set_req.action = "set";
        set_req.principal = "rowan";
        set_req.has_slots = true;
        set_req.slots = 8;
        CHECK_OK(pool.execute(set_req, reply));

        ReserveRequest acq;
        acq.action = "acquire";
        acq.owner = "emma";
        acq.has_slots = true;
        acq.slots = 2;
        acq.has_minutes = true;
        acq.minutes = 30;
        CHECK_OK(pool.execute(acq, reply));
        CHECK(reply.state == "held");
    }

    ReserveRequest status_req;
    status_req.action = "status";
    status_req.owner = "emma";

    ReserveRequest acq_idem;
    acq_idem.action = "acquire";
    acq_idem.owner = "emma";
    acq_idem.has_slots = true;
    acq_idem.slots = 2;

    // Warmup so reply.pool / reply.your_lease capacities are hot.
    for (int w = 0; w < 64; ++w) {
        CHECK_OK(pool.execute(status_req, reply));
        CHECK_OK(pool.execute(acq_idem, reply));
    }

    constexpr std::size_t kBatch = 64;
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
                int avail = 0;
                bool held = false;
                const bool ok1 = pool.check_slot("emma", 2, false, avail, &held);
                const bool ok2 = pool.check_slot("stella", 4, false, avail, nullptr);
                const Status s1 = pool.execute(status_req, reply);
                const Status s2 = pool.execute(acq_idem, reply);
                sink += static_cast<std::uint64_t>(ok1) + static_cast<std::uint64_t>(ok2) +
                        static_cast<std::uint64_t>(s1.ok()) + static_cast<std::uint64_t>(s2.ok());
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

    CHECK(sink == batches * kBatch * 4u);
    if (!kSanitizedBuild) {
        check::report(allocs_during == 0 && bytes_during == 0, "allocs_during == 0", __FILE__, __LINE__,
                      "got allocs=" + std::to_string(allocs_during));
    }

    std::printf("A6_RESERVE_BENCH ops=%llu p50_ns=%.2f p99_ns=%.2f p999_ns=%.2f allocs=%llu bytes=%llu sanitized=%d\n",
                static_cast<unsigned long long>(batches * kBatch),
                p50, p99, p999,
                static_cast<unsigned long long>(allocs_during),
                static_cast<unsigned long long>(bytes_during),
                kSanitizedBuild ? 1 : 0);
    return check::finish("app_jobs_bench");
}
