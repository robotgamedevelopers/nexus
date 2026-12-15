#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <malloc.h>
#endif

#include "bus.h"
#include "fs.h"
#include "journal.h"
#include "nexus/vault/format.h"
#include "nexus/vault/redactor.h"
#include "store.h"
#include "traits.h"

namespace bus = nexus::app::bus;
namespace store = nexus::app::store;
namespace vault = nexus::app::vault;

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

#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#if defined(__has_feature)
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer) && !__has_feature(memory_sanitizer)
#define NEXUS_HOOK_OPERATOR_NEW 1
#endif
#else
#define NEXUS_HOOK_OPERATOR_NEW 1
#endif
#endif

thread_local int tl_alloc_depth = 0;
thread_local std::uint64_t tl_alloc_count = 0;
thread_local std::uint64_t tl_alloc_bytes = 0;

struct AllocScope {
    AllocScope() {
        tl_alloc_count = 0;
        tl_alloc_bytes = 0;
        ++tl_alloc_depth;
    }
    ~AllocScope() { --tl_alloc_depth; }
};

#define BENCH_CHECK(cond, msg)                                                                      \
    do {                                                                                            \
        if (!(cond)) {                                                                              \
            std::fprintf(stderr, "BENCH_CHECK FAILED: %s (%s:%d)\n", (msg), __FILE__, __LINE__);  \
            std::abort();                                                                           \
        }                                                                                           \
    } while (0)

} // namespace

#if defined(NEXUS_HOOK_OPERATOR_NEW)
namespace {

void* hooked_malloc(std::size_t size) {
    if (tl_alloc_depth > 0) {
        ++tl_alloc_count;
        tl_alloc_bytes += size;
    }
    void* p = std::malloc(size == 0 ? 1 : size);
    while (!p) {
        std::new_handler nh = std::get_new_handler();
        if (!nh) throw std::bad_alloc();
        nh();
        p = std::malloc(size == 0 ? 1 : size);
    }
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

} // namespace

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
#endif // NEXUS_HOOK_OPERATOR_NEW

namespace {

using SteadyClock = std::chrono::steady_clock;

template <class Fn>
void run_bench(const char* name, std::size_t iters, bool require_zero_alloc, Fn&& fn) {
    for (std::size_t i = 0; i < 64; ++i) fn(i);

    std::vector<double> samples_ns;
    samples_ns.reserve(iters);
    std::uint64_t allocs = 0;
    std::uint64_t alloc_bytes = 0;

    const auto wall_start = SteadyClock::now();
    {
        AllocScope scope;
        for (std::size_t i = 0; i < iters; ++i) {
            const auto t0 = SteadyClock::now();
            fn(i + 64);
            const auto t1 = SteadyClock::now();
            samples_ns.push_back(std::chrono::duration<double, std::nano>(t1 - t0).count());
        }
        allocs = tl_alloc_count;
        alloc_bytes = tl_alloc_bytes;
    }
    const auto wall_end = SteadyClock::now();
    const double wall_sec = std::chrono::duration<double>(wall_end - wall_start).count();
    const double ops_per_sec = wall_sec > 0.0 ? static_cast<double>(iters) / wall_sec : 0.0;

    std::sort(samples_ns.begin(), samples_ns.end());
    auto pct = [&](double q) {
        if (samples_ns.empty()) return 0.0;
        const std::size_t idx = std::min<std::size_t>(samples_ns.size() - 1,
                                                     static_cast<std::size_t>(q * static_cast<double>(samples_ns.size())));
        return samples_ns[idx];
    };

    std::printf("%-38s iters=%7zu ops/s=%10.0f p50=%8.1fns p99=%8.1fns p99.9=%8.1fns allocs=%llu bytes=%llu\n",
                name, iters, ops_per_sec, pct(0.50), pct(0.99), pct(0.999),
                static_cast<unsigned long long>(allocs), static_cast<unsigned long long>(alloc_bytes));
    if (require_zero_alloc && !kSanitizedBuild) {
        BENCH_CHECK(allocs == 0, name);
    }
}

class BenchMemAppendFile final : public store::AppendFile {
public:
    store::Status append(store::ByteSpan data) override {
        bytes_ += data.size();
        sink_ ^= data.empty() ? 0 : data[0];
        return store::Status::ok();
    }
    store::Status sync() override { return store::Status::ok(); }
    store::Status size(std::uint64_t& bytes) const override {
        bytes = bytes_;
        return store::Status::ok();
    }
private:
    std::uint64_t bytes_ = 0;
    volatile std::uint8_t sink_ = 0;
};

class NullBenchFs final : public store::Fs {
public:
    store::Status make_dir(const std::string&) override { return store::Status::ok(); }
    store::Status list(const std::string&, std::vector<std::string>&) override { return store::Status::ok(); }
    store::Status read_whole(const std::string&, store::Bytes&) override { return store::Status::not_found("empty"); }
    store::Status write_new(const std::string&, store::ByteSpan) override { return store::Status::ok(); }
    store::Status rename(const std::string&, const std::string&) override { return store::Status::ok(); }
    store::Status remove(const std::string&) override { return store::Status::ok(); }
    store::Status sync_dir(const std::string&) override { return store::Status::ok(); }
    store::Status open_append(const std::string&, std::unique_ptr<store::AppendFile>& out, std::uint64_t* sz) override {
        out = std::make_unique<BenchMemAppendFile>();
        if (sz) *sz = 0;
        return store::Status::ok();
    }
    store::Status truncate_and_sync(const std::string&, std::uint64_t) override { return store::Status::ok(); }
    store::Status lock(const std::string&, store::LockMode, std::unique_ptr<store::FileLock>& out) override {
        out = std::make_unique<store::FileLock>();
        return store::Status::ok();
    }
    store::Status adopt_lock(const std::string&, int, std::unique_ptr<store::FileLock>& out) override {
        out = std::make_unique<store::FileLock>();
        return store::Status::ok();
    }
};

} // namespace

int main(int argc, char** argv) {
    bool quick = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--quick") quick = true;
    }
    const std::size_t n_fast = quick ? 2000 : 100000;
    const std::size_t n_med = quick ? 200 : 2000;
    const std::size_t n_pq = quick ? 20 : 200;

    std::printf("=== Engine Foundation Zero-Alloc & Throughput Bench (%s, sanitized=%d) ===\n",
                quick ? "quick" : "full", kSanitizedBuild ? 1 : 0);

    // 1. A2 Store hot read paths + journal batch framing
    store::MemFs mem_fs;
    BENCH_CHECK(mem_fs.make_dir("/b").is_ok(), "make_dir");
    store::OpenOptions sopts;
    sopts.auto_compact_bytes = 0;
    std::unique_ptr<store::Store> st;
    BENCH_CHECK(store::Store::open(mem_fs, "/b", sopts, st).is_ok(), "open store");
    BENCH_CHECK(st->transact([](store::Transaction& tx) {
        store::Status s1 = tx.put("cfg", "long_config_key_exceeding_sso_buffer_size_1234",
                                  store::Bytes(256, 0xAB));
        if (!s1.is_ok()) return s1;
        return tx.put("session", "emma_main_session_state_key_9999", store::Bytes(512, 0xCD));
    }).is_ok(), "seed store");

    store::Record rec_scratch;
    rec_scratch.kind.reserve(64);
    rec_scratch.key.reserve(128);
    rec_scratch.value.reserve(512);
    store::Bytes val_scratch;
    val_scratch.reserve(512);

    run_bench("A2 Store::get_into", n_fast, true, [&](std::size_t) {
        const bool ok = st->get_into("cfg", "long_config_key_exceeding_sso_buffer_size_1234", rec_scratch);
        BENCH_CHECK(ok && rec_scratch.value.size() == 256, "get_into hit");
    });
    run_bench("A2 Store::try_get_bytes", n_fast, true, [&](std::size_t) {
        std::uint64_t ver = 0;
        const bool ok = st->try_get_bytes("session", "emma_main_session_state_key_9999", val_scratch, &ver);
        BENCH_CHECK(ok && val_scratch.size() == 512 && ver == 1, "try_get_bytes hit");
    });

    NullBenchFs null_fs;
    store::Journal j(null_fs, "/benchmark/long_journal_directory_beyond_small_string_storage");
    store::Journal::Recovery jrec;
    BENCH_CHECK(j.open(1, false, jrec).is_ok(), "open journal");
    store::Bytes batch_payload(128, 0x55);
    std::uint64_t jseq = 1;
    run_bench("A2 Journal::commit_batch", n_fast, true, [&](std::size_t) {
        BENCH_CHECK(j.commit_batch(jseq++, 1, 1, batch_payload).is_ok(), "journal commit");
    });

    // 2. A3 Vault Redactor::scrub_into (clean + secret-bearing) & PQ seal/open
    vault::Redactor red;
    red.add_secret_view("NEXUS_API_KEY", "super-secret-value-exceeding-minimum-len-42");
    std::string clean_msg;
    while (clean_msg.size() < 512) clean_msg += "Normal operational status event; zero secret material present. ";
    clean_msg.resize(512);
    const std::string dirty_msg = "Authorization: Bearer super-secret-value-exceeding-minimum-len-42 and "
                                  "sk-ant-api03-abcdefghijklmnopqrstuvwxyz0123456 end";
    vault::RedactScratch red_sc;
    red_sc.work.reserve(1024);
    red_sc.tmp.reserve(1024);
    red_sc.repl.reserve(128);
    std::string red_out;
    red_out.reserve(1024);

    run_bench("A3 Redactor::scrub_into(clean)", n_fast, true, [&](std::size_t) {
        red.scrub_into(clean_msg, red_sc, red_out);
        BENCH_CHECK(red_out.size() == 512, "clean length");
    });
    run_bench("A3 Redactor::scrub_into(secret)", n_fast, true, [&](std::size_t) {
        red.scrub_into(dirty_msg, red_sc, red_out);
        BENCH_CHECK(red_out.find("super-secret") == std::string::npos &&
                    red_out.find("sk-ant-") == std::string::npos, "scrubbed secret");
    });

    vault::PqIdentity pq_id;
    std::uint8_t pq_seed[64]{};
    for (std::size_t i = 0; i < 64; ++i) pq_seed[i] = static_cast<std::uint8_t>(i + 1);
    BENCH_CHECK(vault::identity_from_seed(pq_seed, pq_id, "nxpq").ok(), "pq seed");
    vault::VaultPayload vp;
    vp.generation = 1;
    vp.secrets.emplace("K", vault::SecretBytes("secret-value-for-bench"));
    std::vector<vault::PqPublicKey> recips = {pq_id.pub};
    std::vector<std::uint8_t> sealed;
    run_bench("A3 PQ seal_vault_v2+open_vault_v2", n_pq, false, [&](std::size_t) {
        sealed.clear();
        BENCH_CHECK(vault::seal_vault_v2("emma", recips, vp, sealed, 256).ok(), "seal ok");
        vault::VaultPayload dec;
        BENCH_CHECK(vault::open_vault_v2(sealed, "emma", pq_id, dec).ok(), "open ok");
    });

    // 3. A9 Bus BuiltinSecretScanner & BusEngine::dispatch_session(sid, scratch)
    bus::BuiltinSecretScanner scanner;
    scanner.add_known_secret("bench_key", "vault-bench-known-secret-xyz987654");
    const std::string bus_clean_txt = "Coordinator status: stream healthy, 200 messages processed with bearer=none and api_key: [REDACTED]";
    bus::ScanScratch bus_scan_sc;
    bus::ScanResult bus_scan_res;
    bus_scan_res.redacted_text.reserve(512);

    run_bench("A9 BuiltinSecretScanner::scan(Refuse)", n_fast, true, [&](std::size_t) {
        const bus::ScanResult sr = scanner.scan(bus_clean_txt, bus::SecretPolicy::Refuse);
        BENCH_CHECK(sr.clean, "scan clean");
    });
    run_bench("A9 SecretScanner::scan_into(Redact)", n_fast, true, [&](std::size_t) {
        scanner.scan_into(bus_clean_txt, bus::SecretPolicy::Redact, bus_scan_sc, bus_scan_res);
        BENCH_CHECK(bus_scan_res.clean && bus_scan_res.redacted_text.size() == bus_clean_txt.size(), "scan_into clean");
    });

    bus::MemoryStoreBackend bus_store;
    bus::ManualClock bus_clock(1796000000000ull);
    bus::NullWakeSink bus_sink;
    bus::BusOptions bopts;
    bopts.auto_commit_sink = true;
    bus::BusEngine eng(bus_store, bus_clock, scanner, bus_sink, bopts);
    BENCH_CHECK(eng.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
    BENCH_CHECK(eng.add_ai("emma").ok, "add emma");
    BENCH_CHECK(eng.add_ai("rowan").ok, "add rowan");
    std::uint64_t s_emma = 0, s_rowan = 0;
    BENCH_CHECK(eng.open_session("emma", s_emma, "main", "local", true).ok, "open emma");
    BENCH_CHECK(eng.open_session("rowan", s_rowan, "main", "local", true).ok, "open rowan");

    bus::DispatchScratch d_sc;
    run_bench("A9 BusEngine::dispatch_session(idle)", n_fast, true, [&](std::size_t) {
        const bus::DispatchReport rep = eng.dispatch_session(s_rowan, d_sc);
        BENCH_CHECK(rep.status.ok && rep.attempted_messages == 0, "idle dispatch ok");
    });

    std::unique_ptr<bus::MemoryStoreBackend> bus_store_rt = std::make_unique<bus::MemoryStoreBackend>();
    std::unique_ptr<bus::BusEngine> rt_eng = std::make_unique<bus::BusEngine>(*bus_store_rt, bus_clock, scanner, bus_sink, bopts);
    std::uint64_t r_emma = 0, r_rowan = 0;
    auto reset_rt = [&]() {
        rt_eng.reset();
        bus_store_rt = std::make_unique<bus::MemoryStoreBackend>();
        rt_eng = std::make_unique<bus::BusEngine>(*bus_store_rt, bus_clock, scanner, bus_sink, bopts);
        BENCH_CHECK(rt_eng->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "rt init");
        BENCH_CHECK(rt_eng->add_ai("emma").ok, "rt emma");
        BENCH_CHECK(rt_eng->add_ai("rowan").ok, "rt rowan");
        BENCH_CHECK(rt_eng->open_session("emma", r_emma, "main", "local", true).ok, "rt s1");
        BENCH_CHECK(rt_eng->open_session("rowan", r_rowan, "main", "local", true).ok, "rt s2");
    };
    reset_rt();
    bus::DispatchScratch rt_sc;
    run_bench("A9 BusEngine::send+dispatch(steady)", n_med, false, [&](std::size_t i) {
        if ((i & 31u) == 0u) {
            reset_rt();
        }
        const bus::SendReceipt rc = rt_eng->send(bus::SendRequest{
            r_emma, {}, "rowan", "bench-" + std::to_string(i), "hello zero-copy benchmark body", {}, {}});
        BENCH_CHECK(rc.status.ok, "send ok");
        const bus::DispatchReport dr = rt_eng->dispatch_session(r_rowan, rt_sc);
        BENCH_CHECK(dr.status.ok && dr.delivered_messages == 1, "delivered ok");
    });

    BENCH_CHECK(st->close().is_ok(), "close store");
    std::printf("engine_foundation_bench: ALL zero-alloc & throughput assertions PASSED\n");
    return 0;
}
