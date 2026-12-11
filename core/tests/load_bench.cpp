// Rocketnet-grade load, allocation, latency, and throughput benchmarks for nexus core:
//   Benchmark 1: AES-256-OCB3 & OcbSession::seal_mosh/open_mosh (64 B, 1200 B, 16 KiB)
//   Benchmark 2: core::link::Session 32-channel multiplexed load (256 MiB bidir + 64 B control bursts, 1M+ pkts)
//   Benchmark 3: core::interface::Session 240 Hz frame-boundary IPC concurrent with 16 channels + 16 held children
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <malloc.h>
#else
#include <sys/resource.h>
#endif

#include "check.h"
#include "crypto/crypto.h"
#include "held/held.h"
#include "interface/interface.h"
#include "link/link.h"
#include "platform/platform.h"

namespace crypto = nexus::core::crypto;
namespace held = nexus::core::held;
namespace iface = nexus::core::interface;
namespace link = nexus::core::link;
namespace platform = nexus::core::platform;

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

std::atomic<std::uint64_t> g_alloc_count{0};
std::atomic<std::uint64_t> g_alloc_bytes{0};
thread_local int tl_alloc_depth = 0;
thread_local std::uint64_t tl_alloc_count = 0;
thread_local std::uint64_t tl_alloc_bytes = 0;

struct AllocSnapshot {
    std::uint64_t count = 0;
    std::uint64_t bytes = 0;
};

struct ThreadAllocScope {
    bool active = true;
    ThreadAllocScope() { ++tl_alloc_depth; }
    ~ThreadAllocScope() {
        if (active) --tl_alloc_depth;
    }
    static void reset_thread() {
        tl_alloc_count = 0;
        tl_alloc_bytes = 0;
    }
    static AllocSnapshot read_thread() { return {tl_alloc_count, tl_alloc_bytes}; }
    static void reset_global() {
        g_alloc_count.store(0, std::memory_order_relaxed);
        g_alloc_bytes.store(0, std::memory_order_relaxed);
    }
    static AllocSnapshot read_global() {
        return {g_alloc_count.load(std::memory_order_relaxed), g_alloc_bytes.load(std::memory_order_relaxed)};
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
        g_alloc_count.fetch_add(1, std::memory_order_relaxed);
        g_alloc_bytes.fetch_add(size, std::memory_order_relaxed);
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
        g_alloc_count.fetch_add(1, std::memory_order_relaxed);
        g_alloc_bytes.fetch_add(size, std::memory_order_relaxed);
    }
    return std::malloc(size == 0 ? 1 : size);
}

void* hooked_aligned_malloc(std::size_t size, std::align_val_t align) {
    std::size_t a = static_cast<std::size_t>(align);
    if (a < sizeof(void*)) a = sizeof(void*);
    if (tl_alloc_depth > 0) {
        ++tl_alloc_count;
        tl_alloc_bytes += size;
        g_alloc_count.fetch_add(1, std::memory_order_relaxed);
        g_alloc_bytes.fetch_add(size, std::memory_order_relaxed);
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
#endif  // NEXUS_HOOK_OPERATOR_NEW

namespace {

using SteadyClock = std::chrono::steady_clock;

double peak_rss_mib() {
#if defined(_WIN32)
    return 0.0;
#else
    struct rusage ru{};
    if (::getrusage(RUSAGE_SELF, &ru) != 0) return 0.0;
#if defined(__APPLE__)
    return static_cast<double>(ru.ru_maxrss) / (1024.0 * 1024.0);
#else
    return static_cast<double>(ru.ru_maxrss) / 1024.0;
#endif
#endif
}

template <typename T>
struct Percentiles {
    T p50{};
    T p99{};
    T p999{};
    T max{};
};

template <typename T>
Percentiles<T> compute_percentiles(std::vector<T>& vals) {
    Percentiles<T> out{};
    if (vals.empty()) return out;
    std::sort(vals.begin(), vals.end());
    auto at = [&](double q) -> T {
        std::size_t idx = static_cast<std::size_t>(std::floor(q * static_cast<double>(vals.size() - 1)));
        return vals[idx];
    };
    out.p50 = at(0.50);
    out.p99 = at(0.99);
    out.p999 = at(0.999);
    out.max = vals.back();
    return out;
}

int run_held_echo() {
#if defined(_WIN32)
    (void)_setmode(_fileno(stdin), _O_BINARY);
    (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
    std::setvbuf(stdin, nullptr, _IONBF, 0);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    char buf[512];
    while (std::fgets(buf, sizeof buf, stdin) != nullptr) {
        if (std::strcmp(buf, "quit\n") == 0) break;
        std::fputs(buf, stdout);
        std::fflush(stdout);
    }
    return 0;
}

// ---------- Benchmark 1: AES-256-OCB3 & OcbSession::seal_mosh / open_mosh ----------

void bench_crypto_case(std::size_t pt_len, std::size_t iters) {
    std::array<std::uint8_t, 32> key{};
    for (std::size_t i = 0; i < key.size(); ++i) key[i] = static_cast<std::uint8_t>(0x30u + i);

    crypto::AesOcb ocb256;
    CHECK(ocb256.init(key.data(), key.size()).ok());
    crypto::OcbSession sess;
    CHECK(sess.init(key.data(), key.size()).ok());

    std::vector<std::uint8_t> pt(pt_len);
    for (std::size_t i = 0; i < pt_len; ++i) pt[i] = static_cast<std::uint8_t>(i * 73u + 19u);
    std::vector<std::uint8_t> ct(pt_len);
    std::vector<std::uint8_t> dec(pt_len);
    std::array<std::uint8_t, crypto::kOcbNonceSize> nonce{};
    std::array<std::uint8_t, crypto::kOcbTagSize> tag{};
    const std::array<std::uint8_t, 16> aad{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

    std::vector<std::uint8_t> mosh_pkt;
    mosh_pkt.reserve(crypto::kMoshWireNonceSize + pt_len + crypto::kOcbTagSize);
    std::vector<std::uint8_t> mosh_plain;
    mosh_plain.reserve(pt_len);

    // Pre-size latency sample buffer (batches of 16 ops if iters > 65536 to keep timer overhead tiny & zero alloc).
    const std::size_t batch = (iters > 65536) ? 16 : 1;
    const std::size_t n_batches = iters / batch;
    std::vector<double> samples_ns(n_batches);

    // 1A: Raw AesOcb 256-bit seal
    for (std::size_t w = 0; w < 64; ++w) {
        crypto::make_mosh_nonce(w + 1, nonce.data());
        CHECK(ocb256.seal(nonce.data(), aad.data(), aad.size(), pt.data(), pt_len, ct.data(), tag.data()).ok());
    }
    ThreadAllocScope::reset_thread();
    std::uint64_t sink = 0;
    const auto t0_seal = SteadyClock::now();
    {
        ThreadAllocScope scope;
        for (std::size_t b = 0; b < n_batches; ++b) {
            const auto bs = SteadyClock::now();
            for (std::size_t j = 0; j < batch; ++j) {
                std::uint64_t seq = static_cast<std::uint64_t>(b * batch + j + 1);
                crypto::make_mosh_nonce(seq, nonce.data());
                (void)ocb256.seal(nonce.data(), aad.data(), aad.size(), pt.data(), pt_len, ct.data(), tag.data());
                sink += ct[0] + tag[0];
            }
            const auto be = SteadyClock::now();
            samples_ns[b] = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(be - bs).count()) /
                            static_cast<double>(batch);
        }
    }
    const auto t1_seal = SteadyClock::now();
    const AllocSnapshot a_seal = ThreadAllocScope::read_thread();
    const double sec_seal = std::chrono::duration<double>(t1_seal - t0_seal).count();
    const double ops_seal = static_cast<double>(n_batches * batch);
    const auto p_seal = compute_percentiles(samples_ns);

    // 1B: Raw AesOcb 256-bit open (valid ciphertexts across cycling nonces)
    constexpr std::size_t kOpenRing = 64;
    std::vector<std::vector<std::uint8_t>> ring_ct(kOpenRing, std::vector<std::uint8_t>(pt_len));
    std::vector<std::array<std::uint8_t, crypto::kOcbTagSize>> ring_tag(kOpenRing);
    std::vector<std::array<std::uint8_t, crypto::kOcbNonceSize>> ring_nonce(kOpenRing);
    for (std::size_t r = 0; r < kOpenRing; ++r) {
        crypto::make_mosh_nonce(r + 1, ring_nonce[r].data());
        CHECK(ocb256.seal(ring_nonce[r].data(), aad.data(), aad.size(), pt.data(), pt_len,
                          ring_ct[r].data(), ring_tag[r].data()).ok());
    }
    bool open_ok = true;
    ThreadAllocScope::reset_thread();
    const auto t0_open = SteadyClock::now();
    {
        ThreadAllocScope scope;
        for (std::size_t b = 0; b < n_batches; ++b) {
            const auto bs = SteadyClock::now();
            for (std::size_t j = 0; j < batch; ++j) {
                const std::size_t r = (b * batch + j) & (kOpenRing - 1);
                open_ok &= ocb256.open(ring_nonce[r].data(), aad.data(), aad.size(),
                                       ring_ct[r].data(), pt_len, ring_tag[r].data(), dec.data()).ok();
                sink += dec[0];
            }
            const auto be = SteadyClock::now();
            samples_ns[b] = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(be - bs).count()) /
                            static_cast<double>(batch);
        }
    }
    CHECK(open_ok);
    const auto t1_open = SteadyClock::now();
    const AllocSnapshot a_open = ThreadAllocScope::read_thread();
    const double sec_open = std::chrono::duration<double>(t1_open - t0_open).count();
    const auto p_open = compute_percentiles(samples_ns);

    // 1C: OcbSession::seal_mosh
    std::uint64_t mosh_seq = 1000;
    ThreadAllocScope::reset_thread();
    const auto t0_ms = SteadyClock::now();
    {
        ThreadAllocScope scope;
        for (std::size_t b = 0; b < n_batches; ++b) {
            const auto bs = SteadyClock::now();
            for (std::size_t j = 0; j < batch; ++j) {
                (void)sess.seal_mosh(++mosh_seq, pt.data(), pt_len, mosh_pkt);
                sink += mosh_pkt[0];
            }
            const auto be = SteadyClock::now();
            samples_ns[b] = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(be - bs).count()) /
                            static_cast<double>(batch);
        }
    }
    const auto t1_ms = SteadyClock::now();
    const AllocSnapshot a_ms = ThreadAllocScope::read_thread();
    const double sec_ms = std::chrono::duration<double>(t1_ms - t0_ms).count();
    const auto p_ms = compute_percentiles(samples_ns);

    // 1D: OcbSession::open_mosh (note replay guard: monotonic seqs across each open)
    std::vector<std::uint8_t> fixed_pkt;
    CHECK(sess.seal_mosh(1ULL << 50, pt.data(), pt_len, fixed_pkt).ok());
    std::uint64_t out_seq = 0;
    std::vector<std::vector<std::uint8_t>> open_pkts(batch);
    for (std::size_t j = 0; j < batch; ++j) {
        CHECK(sess.seal_mosh((1ULL << 51) + j, pt.data(), pt_len, open_pkts[j]).ok());
    }
    // Check roundtrip with fresh monotonic stream
    crypto::OcbSession sess_tx, sess_rx;
    CHECK(sess_tx.init(key.data(), key.size()).ok());
    CHECK(sess_rx.init(key.data(), key.size()).ok());
    std::uint64_t rx_seq = 0;
    CHECK(sess_tx.seal_mosh(1, pt.data(), pt_len, fixed_pkt).ok());
    CHECK(sess_rx.open_mosh(fixed_pkt.data(), fixed_pkt.size(), rx_seq, mosh_plain).ok());
    CHECK(mosh_plain == pt);

    // Pre-generate ring of valid distinct packets with increasing seq so open_mosh passes replay & AEAD every iteration.
    std::vector<std::uint8_t> ring_pkt = fixed_pkt;
    crypto::AesOcb raw_helper;
    CHECK(raw_helper.init(key.data(), key.size()).ok());
    ThreadAllocScope::reset_thread();
    double open_mosh_elapsed_ns = 0.0;
    std::uint64_t mo_seq_base = 100;
    for (std::size_t b = 0; b < n_batches; ++b) {
        for (std::size_t j = 0; j < batch; ++j) {
            std::uint64_t s = mo_seq_base++;
            for (std::size_t k = 0; k < 8; ++k) open_pkts[j][k] = static_cast<std::uint8_t>((s >> ((7 - k) * 8)) & 0xFFu);
            crypto::make_mosh_nonce(s, nonce.data());
            (void)raw_helper.seal(nonce.data(), nullptr, 0, pt.data(), pt_len,
                                  open_pkts[j].data() + crypto::kMoshWireNonceSize,
                                  open_pkts[j].data() + crypto::kMoshWireNonceSize + pt_len);
        }
        const auto bs = SteadyClock::now();
        {
            ThreadAllocScope scope;
            for (std::size_t j = 0; j < batch; ++j) {
                (void)sess_rx.open_mosh(open_pkts[j].data(), open_pkts[j].size(), out_seq, mosh_plain);
                sink += mosh_plain[0];
            }
        }
        const auto be = SteadyClock::now();
        double dt = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(be - bs).count());
        open_mosh_elapsed_ns += dt;
        samples_ns[b] = dt / static_cast<double>(batch);
    }
    const AllocSnapshot a_mo = ThreadAllocScope::read_thread();
    const double sec_mo = open_mosh_elapsed_ns * 1e-9;
    const auto p_mo = compute_percentiles(samples_ns);

    auto mib_s = [&](double sec) {
        return (ops_seal * static_cast<double>(pt_len)) / (1024.0 * 1024.0 * (sec > 0.0 ? sec : 1e-9));
    };
    auto kpps = [&](double sec) { return ops_seal / (1000.0 * (sec > 0.0 ? sec : 1e-9)); };
    auto ap = [&](const AllocSnapshot& a) { return static_cast<double>(a.count) / ops_seal; };
    auto bp = [&](const AllocSnapshot& a) { return static_cast<double>(a.bytes) / ops_seal; };

    std::printf(
        "B1 pt=%5zu B | AesOcb256.seal   : %7.1f MiB/s | %8.1f kpps | p50=%6.0f p99=%6.0f p99.9=%6.0f ns | alloc/pkt=%.3f (%.0f B)\n"
        "B1 pt=%5zu B | AesOcb256.open   : %7.1f MiB/s | %8.1f kpps | p50=%6.0f p99=%6.0f p99.9=%6.0f ns | alloc/pkt=%.3f (%.0f B)\n"
        "B1 pt=%5zu B | OcbSession.seal  : %7.1f MiB/s | %8.1f kpps | p50=%6.0f p99=%6.0f p99.9=%6.0f ns | alloc/pkt=%.3f (%.0f B)\n"
        "B1 pt=%5zu B | OcbSession.open  : %7.1f MiB/s | %8.1f kpps | p50=%6.0f p99=%6.0f p99.9=%6.0f ns | alloc/pkt=%.3f (%.0f B) [sink=%llu]\n",
        pt_len, mib_s(sec_seal), kpps(sec_seal), p_seal.p50, p_seal.p99, p_seal.p999, ap(a_seal), bp(a_seal),
        pt_len, mib_s(sec_open), kpps(sec_open), p_open.p50, p_open.p99, p_open.p999, ap(a_open), bp(a_open),
        pt_len, mib_s(sec_ms), kpps(sec_ms), p_ms.p50, p_ms.p99, p_ms.p999, ap(a_ms), bp(a_ms),
        pt_len, mib_s(sec_mo), kpps(sec_mo), p_mo.p50, p_mo.p99, p_mo.p999, ap(a_mo), bp(a_mo),
        static_cast<unsigned long long>(sink & 1u));
    std::fflush(stdout);
}

// ---------- Benchmark 2: core::link::Session 32-Channel Multiplexed Load ----------

class BenchClock final : public link::Clock {
public:
    std::int64_t now_ms() override { return now_; }
    void advance(std::int64_t delta) { now_ += delta; }
private:
    std::int64_t now_ = 1000;
};

struct FixedRing {
    static constexpr std::size_t kCap = 4096;
    static constexpr std::size_t kMaxPkt = 4096;
    struct Slot {
        link::Endpoint src;
        std::size_t len = 0;
        std::array<std::uint8_t, kMaxPkt> data{};
    };
    std::vector<Slot> ring;
    std::size_t head = 0, tail = 0, count = 0;

    FixedRing() : ring(kCap) {}
    bool push(const link::Endpoint& src, const std::uint8_t* p, std::size_t len) {
        if (count >= kCap || len > kMaxPkt) return false;
        Slot& s = ring[tail];
        s.src = src;
        s.len = len;
        if (len > 0) std::memcpy(s.data.data(), p, len);
        tail = (tail + 1) % kCap;
        ++count;
        return true;
    }
    bool pop(link::Endpoint& src, std::vector<std::uint8_t>& out) {
        if (count == 0) return false;
        const Slot& s = ring[head];
        src = s.src;
        out.resize(s.len);
        if (s.len > 0) std::memcpy(out.data(), s.data.data(), s.len);
        head = (head + 1) % kCap;
        --count;
        return true;
    }
};

class BenchPort final : public link::DatagramTransport {
public:
    BenchPort(FixedRing& tx, FixedRing& rx, link::Endpoint self_ep)
        : tx_(tx), rx_(rx), self_ep_(std::move(self_ep)) {}

    link::Status send(const link::Endpoint&, const std::uint8_t* data, std::size_t size) override {
        ++tx_packets;
        tx_bytes += size;
        if (!tx_.push(self_ep_, data, size)) return link::Status{link::Code::busy, 0, "ring full"};
        return link::Status{};
    }
    link::Status receive(link::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
        got = rx_.pop(from, out);
        if (got) ++rx_packets;
        return link::Status{};
    }
    std::uint64_t tx_packets = 0;
    std::uint64_t tx_bytes = 0;
    std::uint64_t rx_packets = 0;

private:
    FixedRing& tx_;
    FixedRing& rx_;
    link::Endpoint self_ep_;
};

void bench_link(bool quick, std::uint64_t cap_pkts) {
    const std::size_t kNumChannels = 32;
    const std::size_t kBulkChannels = 30;
    const std::size_t kCtrlChannels = 2;
    const std::uint64_t kTargetBulkBytesTotal = cap_pkts > 0 ? (cap_pkts * 256ULL) : (quick ? (4ULL << 20) : (256ULL << 20));
    const std::uint64_t kTargetTotalPackets = cap_pkts > 0 ? cap_pkts : (quick ? 20000ULL : 1000000ULL);

    std::vector<std::uint8_t> key(32, 0x5Au);
    link::Aes256OcbCipher c_cipher, s_cipher;
    CHECK(link::Aes256OcbCipher::create(key, c_cipher).ok());
    CHECK(link::Aes256OcbCipher::create(key, s_cipher).ok());

    FixedRing q_c2s, q_s2c;
    link::Endpoint c_ep{"10.0.0.1", 41001}, s_ep{"10.0.0.2", 60001};
    BenchPort c_port(q_c2s, q_s2c, c_ep), s_port(q_s2c, q_c2s, s_ep);
    BenchClock clock;

    link::SessionOptions c_opt, s_opt;
    link::MemoryEpochStore c_opt_epochs;
    c_opt.epochs = &c_opt_epochs;
    link::MemoryEpochStore s_opt_epochs;
    s_opt.epochs = &s_opt_epochs;
    c_opt.role = link::Role::client;
    c_opt.peer = s_ep;
    c_opt.max_fragment_payload = 1200;
    c_opt.max_diff_bytes = 4096;
    c_opt.tx_queue_limit = 262144;
    c_opt.rx_window_bytes = 131072;
    c_opt.pacing_ms = 1;
    c_opt.heartbeat_ms = 5000;
    c_opt.outage_threshold_ms = 60000;

    s_opt.role = link::Role::server;
    s_opt.peer = c_ep;
    s_opt.max_fragment_payload = 1200;
    s_opt.max_diff_bytes = 4096;
    s_opt.tx_queue_limit = 262144;
    s_opt.rx_window_bytes = 131072;
    s_opt.pacing_ms = 1;
    s_opt.heartbeat_ms = 5000;
    s_opt.outage_threshold_ms = 60000;

    link::Session client(c_opt, c_cipher, c_port, clock);
    link::Session server(s_opt, s_cipher, s_port, clock);

    std::vector<link::ChannelId> ch_ids(kNumChannels);
    for (std::size_t i = 0; i < kNumChannels; ++i) {
        std::string name = (i < kBulkChannels) ? ("bulk_" + std::to_string(i)) : ("ctrl_" + std::to_string(i - kBulkChannels));
        CHECK(client.open_channel(name, ch_ids[i]).ok());
    }
    for (int i = 0; i < 8; ++i) {
        clock.advance(1);
        CHECK(client.tick().ok());
        CHECK(server.tick().ok());
    }
    CHECK(server.channels().size() == kNumChannels);

    constexpr std::size_t kBulkWriteSz = 4096;
    constexpr std::size_t kCtrlWriteSz = 64;
    std::vector<std::uint8_t> bulk_chunk(kBulkWriteSz, 0xA5);
    std::array<std::uint8_t, kCtrlWriteSz> ctrl_tx_buf{};
    std::vector<std::uint8_t> read_scratch(65536);

    const std::uint64_t per_dir_bulk_target = kTargetBulkBytesTotal / 2;
    std::uint64_t c2s_queued = 0, s2c_queued = 0;
    std::uint64_t c2s_delivered = 0, s2c_delivered = 0;
    std::uint64_t ctrl_sent = 0, ctrl_recv = 0;

    struct InFlightCtrl {
        bool pending = false;
        SteadyClock::time_point sent_at{};
        std::uint64_t sent_turn = 0;
        std::size_t read_acc = 0;
    };
    std::array<InFlightCtrl, kCtrlChannels> c2s_ctrl{}, s2c_ctrl{};

    std::vector<double> ctrl_lat_us;
    std::vector<double> ctrl_turns;
    ctrl_lat_us.reserve(quick ? 10000 : 120000);
    ctrl_turns.reserve(quick ? 10000 : 120000);

    std::uint64_t turn = 0;
    ThreadAllocScope::reset_thread();
    const auto t0 = SteadyClock::now();
    {
        ThreadAllocScope scope;
        while (c2s_delivered < per_dir_bulk_target || s2c_delivered < per_dir_bulk_target ||
               (c_port.tx_packets + s_port.tx_packets) < kTargetTotalPackets) {
            ++turn;
            // Refill bulk queues when below watermark so all 30 bulk channels stay saturated.
            if (c2s_queued < per_dir_bulk_target) {
                for (std::size_t i = 0; i < kBulkChannels && c2s_queued < per_dir_bulk_target; ++i) {
                    link::ChannelStatus st;
                    if (client.channel_status(ch_ids[i], st) && st.tx_pending_bytes < 65536) {
                        std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(kBulkWriteSz, per_dir_bulk_target - c2s_queued));
                        if (client.write_channel(ch_ids[i], bulk_chunk.data(), n).ok()) c2s_queued += n;
                    }
                }
            }
            if (s2c_queued < per_dir_bulk_target) {
                for (std::size_t i = 0; i < kBulkChannels && s2c_queued < per_dir_bulk_target; ++i) {
                    link::ChannelStatus st;
                    if (server.channel_status(ch_ids[i], st) && st.tx_pending_bytes < 65536) {
                        std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(kBulkWriteSz, per_dir_bulk_target - s2c_queued));
                        if (server.write_channel(ch_ids[i], bulk_chunk.data(), n).ok()) s2c_queued += n;
                    }
                }
            }

            // Inject 64-byte interactive control bursts on both control channels if ready.
            for (std::size_t c = 0; c < kCtrlChannels; ++c) {
                link::ChannelId cid = ch_ids[kBulkChannels + c];
                if (!c2s_ctrl[c].pending) {
                    c2s_ctrl[c].pending = true;
                    c2s_ctrl[c].sent_at = SteadyClock::now();
                    c2s_ctrl[c].sent_turn = turn;
                    c2s_ctrl[c].read_acc = 0;
                    CHECK(client.write_channel(cid, ctrl_tx_buf.data(), kCtrlWriteSz).ok());
                    ++ctrl_sent;
                }
                if (!s2c_ctrl[c].pending) {
                    s2c_ctrl[c].pending = true;
                    s2c_ctrl[c].sent_at = SteadyClock::now();
                    s2c_ctrl[c].sent_turn = turn;
                    s2c_ctrl[c].read_acc = 0;
                    CHECK(server.write_channel(cid, ctrl_tx_buf.data(), kCtrlWriteSz).ok());
                    ++ctrl_sent;
                }
            }

            clock.advance(1);
            CHECK(client.tick().ok());
            CHECK(server.tick().ok());
            // Drain server & client reads.
            for (std::size_t i = 0; i < kBulkChannels; ++i) {
                std::size_t got = 0;
                while (server.read_channel(ch_ids[i], read_scratch.data(), read_scratch.size(), got).ok() && got > 0) {
                    c2s_delivered += got;
                }
                while (client.read_channel(ch_ids[i], read_scratch.data(), read_scratch.size(), got).ok() && got > 0) {
                    s2c_delivered += got;
                }
            }
            for (std::size_t c = 0; c < kCtrlChannels; ++c) {
                link::ChannelId cid = ch_ids[kBulkChannels + c];
                std::size_t got = 0;
                while (server.read_channel(cid, read_scratch.data(), kCtrlWriteSz - c2s_ctrl[c].read_acc, got).ok() && got > 0) {
                    c2s_ctrl[c].read_acc += got;
                    if (c2s_ctrl[c].read_acc == kCtrlWriteSz) {
                        auto dt_us = std::chrono::duration<double, std::micro>(SteadyClock::now() - c2s_ctrl[c].sent_at).count();
                        if (c2s_delivered < per_dir_bulk_target || s2c_delivered < per_dir_bulk_target) {
                            ctrl_lat_us.push_back(dt_us);
                            ctrl_turns.push_back(static_cast<double>(turn - c2s_ctrl[c].sent_turn + 1));
                        }
                        c2s_ctrl[c].pending = false;
                        ++ctrl_recv;
                    }
                }
                while (client.read_channel(cid, read_scratch.data(), kCtrlWriteSz - s2c_ctrl[c].read_acc, got).ok() && got > 0) {
                    s2c_ctrl[c].read_acc += got;
                    if (s2c_ctrl[c].read_acc == kCtrlWriteSz) {
                        auto dt_us = std::chrono::duration<double, std::micro>(SteadyClock::now() - s2c_ctrl[c].sent_at).count();
                        if (c2s_delivered < per_dir_bulk_target || s2c_delivered < per_dir_bulk_target) {
                            ctrl_lat_us.push_back(dt_us);
                            ctrl_turns.push_back(static_cast<double>(turn - s2c_ctrl[c].sent_turn + 1));
                        }
                        s2c_ctrl[c].pending = false;
                        ++ctrl_recv;
                    }
                }
            }
        }
    }
    const auto t1 = SteadyClock::now();
    const AllocSnapshot allocs = ThreadAllocScope::read_thread();
    const double wall_s = std::chrono::duration<double>(t1 - t0).count();

    const std::uint64_t total_payload_bytes = c2s_delivered + s2c_delivered + ctrl_recv * kCtrlWriteSz;
    const std::uint64_t total_pkts = c_port.tx_packets + s_port.tx_packets;
    const double payload_mib = static_cast<double>(total_payload_bytes) / (1024.0 * 1024.0);
    const double throughput_mib_s = payload_mib / (wall_s > 0.0 ? wall_s : 1e-9);
    const double kpps = static_cast<double>(total_pkts) / (1000.0 * (wall_s > 0.0 ? wall_s : 1e-9));
    const auto p_lat = compute_percentiles(ctrl_lat_us);
    const auto p_turns = compute_percentiles(ctrl_turns);

    CHECK(c2s_delivered >= per_dir_bulk_target);
    CHECK(s2c_delivered >= per_dir_bulk_target);
    CHECK(ctrl_recv > 0 && ctrl_sent >= ctrl_recv);
    CHECK(total_pkts >= kTargetTotalPackets);

    std::printf(
        "B2 link 32ch | payload=%.1f MiB | pkts=%llu | wall=%.3fs | tput=%.1f MiB/s (%.1f kpps) | "
        "ctrl64_us p50=%.1f p99=%.1f p99.9=%.1f | ctrl64_turns p50=%.0f p99=%.0f p99.9=%.0f | "
        "alloc/pkt=%.3f (%.0f B) | rss=%.1f MiB\n",
        payload_mib, static_cast<unsigned long long>(total_pkts), wall_s, throughput_mib_s, kpps,
        p_lat.p50, p_lat.p99, p_lat.p999, p_turns.p50, p_turns.p99, p_turns.p999,
        static_cast<double>(allocs.count) / static_cast<double>(total_pkts),
        static_cast<double>(allocs.bytes) / static_cast<double>(total_pkts),
        peak_rss_mib());
    std::fflush(stdout);
}

// ---------- Benchmark 3: core::interface::Session 240 Hz IPC + 16 Channels + 16 Held Children ----------

void bench_interface(const std::string& self_exe, bool quick, std::size_t cap_frames) {
    const std::size_t kFrames = cap_frames > 0 ? cap_frames : (quick ? 1000 : 100000);
    const std::size_t kHeldChildren = 16;
    const std::size_t kIpcChannels = 16;

    // 1. Spawn and lend 16 streaming held::Manager child processes.
    held::Manager held_mgr;
    CHECK(held_mgr.open().ok());
    held::Epoch app_epoch = 0;
    CHECK(held_mgr.begin_app(app_epoch).ok());

    struct ChildStream {
        held::HeldId id = 0;
        platform::Handle stdin_h;
        platform::Handle stdout_h;
    };
    std::vector<ChildStream> children(kHeldChildren);
    for (std::size_t i = 0; i < kHeldChildren; ++i) {
        held::SpawnRequest req;
        req.kind = "echo_stream";
        req.argv = {self_exe, "--held-echo"};
        req.channels.push_back({{0}, "stdin", {}, {}});
        req.channels.push_back({{1}, "stdout", {}, {}});
        held::HeldInfo info;
        CHECK(held_mgr.spawn(req, info).ok());
        children[i].id = info.record.id;

        platform::Handle lend_a, lend_b;
        CHECK(platform::local_pair(lend_a, lend_b).ok());
        held::LendResult lr;
        CHECK(held_mgr.lend(info.record.id, lend_a, lr).ok());
        CHECK(lr.handles_sent == 2);
        CHECK(platform::recv_handle(lend_b, children[i].stdin_h).ok());
        CHECK(platform::recv_handle(lend_b, children[i].stdout_h).ok());
        // Smoke echo once per child.
        CHECK(platform::write_all(children[i].stdin_h, "ok\n", 3).ok());
        char tmp[16]{};
        std::size_t got = 0;
        std::size_t pos = 0;
        while (pos < 3) {
            bool ok = platform::read_some(children[i].stdout_h, tmp + pos, 3 - pos, got).ok();
            CHECK(ok && got > 0);
            if (!ok || got == 0) break;
            pos += got;
        }
        CHECK(std::memcmp(tmp, "ok\n", 3) == 0);
    }

    // 2. Open concurrent server IPC channel stream pair (16 active Channel streams).
    platform::Handle srv_c, srv_a;
    CHECK(platform::local_pair(srv_c, srv_a).ok());
    iface::Session core_srv(iface::Role::core), app_srv(iface::Role::application);
    {
        platform::Status hs;
        std::thread ht([&] {
            hs = app_srv.client_handshake(srv_a, iface::Hello{iface::Side::server, 1, 0, 0, iface::schema_build(), 1, 1});
            iface::Message rdy;
            rdy.kind = iface::MessageKind::ready;
            rdy.ready = {iface::Side::server, "srv-ready"};
            if (hs.ok()) hs = app_srv.send(srv_a, rdy);
        });
        iface::Hello acc;
        CHECK(core_srv.accept_hello(srv_c, acc).ok());
        iface::Message mrdy;
        CHECK(core_srv.recv(srv_c, mrdy).ok());
        ht.join();
        CHECK(hs.ok());
    }

    std::atomic<bool> stop_bg{false};
    std::atomic<std::uint64_t> bg_channel_msgs{0};
    std::atomic<std::uint64_t> bg_held_echoes{0};

    std::thread bg_chan_tx([&] {
        for (std::size_t c = 0; c < kIpcChannels; ++c) {
            iface::Message om;
            om.kind = iface::MessageKind::channel;
            om.channel = {iface::ChannelOp::open, static_cast<std::uint64_t>(c + 1), "ch_" + std::to_string(c), {}, {}};
            if (!app_srv.send(srv_a, om).ok()) return;
        }
        iface::Message dm;
        dm.kind = iface::MessageKind::channel;
        dm.channel.op = iface::ChannelOp::data;
        dm.channel.payload.assign(128, 0x3Cu);
        std::size_t idx = 0;
        while (!stop_bg.load(std::memory_order_relaxed)) {
            dm.channel.id = static_cast<std::uint64_t>((idx % kIpcChannels) + 1);
            if (!app_srv.send(srv_a, dm).ok()) break;
            ++idx;
        }
        for (std::size_t c = 0; c < kIpcChannels; ++c) {
            iface::Message cm;
            cm.kind = iface::MessageKind::channel;
            cm.channel = {iface::ChannelOp::close, static_cast<std::uint64_t>(c + 1), {}, {}, {}};
            (void)app_srv.send(srv_a, cm);
        }
        srv_a.reset();
    });

    std::thread bg_chan_rx([&] {
        iface::Message m;
        std::size_t closed = 0;
        while (core_srv.recv(srv_c, m).ok()) {
            bg_channel_msgs.fetch_add(1, std::memory_order_relaxed);
            if (m.kind == iface::MessageKind::channel && m.channel.op == iface::ChannelOp::close) {
                if (++closed == kIpcChannels) break;
            }
        }
    });

    std::thread bg_held([&] {
        const char msg[] = "ping123\n";
        char rbuf[16];
        std::uint64_t iter = 0;
        while (!stop_bg.load(std::memory_order_relaxed)) {
            for (std::size_t i = 0; i < kHeldChildren; ++i) {
                if (!platform::write_all(children[i].stdin_h, msg, sizeof msg - 1).ok()) break;
            }
            for (std::size_t i = 0; i < kHeldChildren; ++i) {
                std::size_t pos = 0;
                while (pos < sizeof msg - 1) {
                    std::size_t got = 0;
                    if (!platform::read_some(children[i].stdout_h, rbuf + pos, (sizeof msg - 1) - pos, got).ok() || got == 0) break;
                    pos += got;
                }
            }
            bg_held_echoes.fetch_add(kHeldChildren, std::memory_order_relaxed);
            if ((++iter & 127u) == 0u) (void)held_mgr.poll_all();
        }
    });

    // 3. Open window session pair & run kFrames consecutive FrameTick -> Input -> Surface -> Heartbeat cycles.
    platform::Handle win_c, win_a;
    CHECK(platform::local_pair(win_c, win_a).ok());
    iface::Session core_win(iface::Role::core), app_win(iface::Role::application);
    {
        platform::Status hs;
        std::thread ht([&] {
            hs = app_win.client_handshake(win_a, iface::Hello{iface::Side::window, 1, 0, 0, iface::schema_build(), 1, 1});
            iface::Message rdy;
            rdy.kind = iface::MessageKind::ready;
            rdy.ready = {iface::Side::window, "win-ready"};
            if (hs.ok()) hs = app_win.send(win_a, rdy);
        });
        iface::Hello acc;
        CHECK(core_win.accept_hello(win_c, acc).ok());
        iface::Message mrdy;
        CHECK(core_win.recv(win_c, mrdy).ok());
        ht.join();
        CHECK(hs.ok());
    }

    platform::Handle surf_a, surf_b;
    CHECK(platform::local_pair(surf_a, surf_b).ok());

    std::atomic<std::uint64_t> app_alloc_cnt{0}, app_alloc_byt{0};
    std::atomic<bool> app_err{false};

    std::thread app_thread([&] {
        iface::Message in_tick, in_input;
        iface::Message out_sf, out_hb;
        out_sf.kind = iface::MessageKind::surface;
        out_sf.surface = {0, 1920, 1080, 2.0f, iface::SurfaceKind::shm, 7680, 1};
        out_sf.handle = std::move(surf_a);
        out_hb.kind = iface::MessageKind::heartbeat;
        out_hb.heartbeat = {iface::Side::window, 0};

        // Warmup 16 frames
        for (std::size_t f = 0; f < 16; ++f) {
            if (!app_win.recv(win_a, in_tick).ok() || !app_win.recv(win_a, in_input).ok()) { app_err = true; return; }
            out_sf.surface.frame_number = f;
            out_hb.heartbeat.round = f;
            if (!app_win.send(win_a, out_sf).ok() || !app_win.send(win_a, out_hb).ok()) { app_err = true; return; }
        }
        ThreadAllocScope::reset_thread();
        {
            ThreadAllocScope scope;
            for (std::size_t f = 0; f < kFrames; ++f) {
                if (!app_win.recv(win_a, in_tick).ok() || !app_win.recv(win_a, in_input).ok()) { app_err = true; break; }
                out_sf.surface.frame_number = f;
                out_hb.heartbeat.round = f;
                if (!app_win.send(win_a, out_sf).ok() || !app_win.send(win_a, out_hb).ok()) { app_err = true; break; }
            }
        }
        AllocSnapshot s = ThreadAllocScope::read_thread();
        app_alloc_cnt.store(s.count, std::memory_order_relaxed);
        app_alloc_byt.store(s.bytes, std::memory_order_relaxed);
    });

    iface::Message out_tick, out_in;
    out_tick.kind = iface::MessageKind::frame_tick;
    out_tick.frame_tick = {0, 1920, 1080, 960.0f, 540.0f, 2.0f};
    out_in.kind = iface::MessageKind::input;
    out_in.input = {iface::InputKind::key_down, 0, 0x04, 'a', false, false, {}, 0, 0, 0, 0, 0, 0, true, 1920, 1080, 2.0f};
    iface::Message rx_sf, rx_hb;

    // Warmup 16 frames
    for (std::size_t f = 0; f < 16; ++f) {
        out_tick.frame_tick.frame_number = f;
        CHECK(core_win.send(win_c, out_tick).ok());
        CHECK(core_win.send(win_c, out_in).ok());
        CHECK(core_win.recv(win_c, rx_sf).ok());
        CHECK(rx_sf.handle.valid());
        CHECK(core_win.recv(win_c, rx_hb).ok());
    }

    std::vector<double> frame_us(kFrames);
    bool core_ok = true;
    ThreadAllocScope::reset_thread();
    const auto t0 = SteadyClock::now();
    {
        ThreadAllocScope scope;
        for (std::size_t f = 0; f < kFrames; ++f) {
            const auto ft0 = SteadyClock::now();
            out_tick.frame_tick.frame_number = f;
            core_ok &= core_win.send(win_c, out_tick).ok();
            core_ok &= core_win.send(win_c, out_in).ok();
            core_ok &= core_win.recv(win_c, rx_sf).ok();
            core_ok &= rx_sf.handle.valid();
            core_ok &= core_win.recv(win_c, rx_hb).ok();
            const auto ft1 = SteadyClock::now();
            frame_us[f] = std::chrono::duration<double, std::micro>(ft1 - ft0).count();
        }
    }
    const auto t1 = SteadyClock::now();
    app_thread.join();
    CHECK(core_ok);
    CHECK(!app_err.load());

    stop_bg.store(true, std::memory_order_relaxed);
    bg_chan_tx.join();
    bg_chan_rx.join();
    bg_held.join();

    const AllocSnapshot core_allocs = ThreadAllocScope::read_thread();
    const std::uint64_t total_frame_allocs = core_allocs.count + app_alloc_cnt.load();
    if (!kSanitizedBuild) CHECK(total_frame_allocs == 0);
    const std::uint64_t total_frame_bytes = core_allocs.bytes + app_alloc_byt.load();
    const double wall_s = std::chrono::duration<double>(t1 - t0).count();
    const auto pf = compute_percentiles(frame_us);

    for (auto& ch : children) {
        (void)platform::write_all(ch.stdin_h, "quit\n", 5);
        ch.stdin_h.reset();
        ch.stdout_h.reset();
        platform::ExitStatus es;
        (void)held_mgr.stop(ch.id, es);
        (void)held_mgr.retire(ch.id);
    }
    CHECK(held_mgr.shutdown().ok());

    std::printf(
        "B3 iface 240Hz | frames=%zu | wall=%.3fs | p50=%.2f p99=%.2f p99.9=%.2f max=%.1f us (budget 4166 us) | "
        "alloc/frame=%.3f (%.0f B) | bg_ch_msgs=%llu | bg_held_echoes=%llu | rss=%.1f MiB\n",
        kFrames, wall_s, pf.p50, pf.p99, pf.p999, pf.max,
        static_cast<double>(total_frame_allocs) / static_cast<double>(kFrames),
        static_cast<double>(total_frame_bytes) / static_cast<double>(kFrames),
        static_cast<unsigned long long>(bg_channel_msgs.load()),
        static_cast<unsigned long long>(bg_held_echoes.load()),
        peak_rss_mib());
    std::fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--held-echo") == 0) return run_held_echo();
    }
    bool quick = true;
    bool run_b1 = false, run_b2 = false, run_b3 = false;
    std::uint64_t cap_pkts = 0;
    std::size_t cap_frames = 0;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--bench") == 0) quick = false;
        else if (std::strcmp(argv[i], "--quick") == 0) quick = true;
        else if (std::strcmp(argv[i], "--b1") == 0) run_b1 = true;
        else if (std::strcmp(argv[i], "--b2") == 0) run_b2 = true;
        else if (std::strcmp(argv[i], "--b3") == 0) run_b3 = true;
        else if (std::strncmp(argv[i], "--cap-pkts=", 11) == 0) cap_pkts = std::strtoull(argv[i] + 11, nullptr, 10);
        else if (std::strncmp(argv[i], "--cap-frames=", 13) == 0) cap_frames = static_cast<std::size_t>(std::strtoull(argv[i] + 13, nullptr, 10));
    }
    if (!run_b1 && !run_b2 && !run_b3) run_b1 = run_b2 = run_b3 = true;

    std::printf("core_load_bench mode=%s sanitized=%d b1=%d b2=%d b3=%d (%s)\n",
                quick ? "quick" : "bench", kSanitizedBuild ? 1 : 0, run_b1, run_b2, run_b3, argv[0]);
    std::fflush(stdout);

    if (run_b1) {
        if (quick) {
            bench_crypto_case(64, 2000);
            bench_crypto_case(1200, 1000);
            bench_crypto_case(16384, 500);
        } else {
            bench_crypto_case(64, 500000);
            bench_crypto_case(1200, 100000);
            bench_crypto_case(16384, 16000);
        }
    }
    if (run_b2) bench_link(quick, cap_pkts);
    std::string self_exe;
    if (!platform::self_path(self_exe).ok()) self_exe = argv[0];
    if (run_b3) bench_interface(self_exe, quick, cap_frames);
    if (run_b1 && run_b2 && run_b3 && !kSanitizedBuild) {
        // Steady-state zero-allocation gate on crypto (up to 16 KiB), link TX/RX, and interface frames.
        std::array<std::uint8_t, 32> key{}; key.fill(0x22);
        crypto::OcbSession zs_tx, zs_rx;
        CHECK(zs_tx.init(key.data(), key.size()).ok());
        CHECK(zs_rx.init(key.data(), key.size()).ok());
        std::vector<std::uint8_t> pt(16384, 0x41), pkt(16384 + 40), out_pt(16384);
        std::uint64_t rseq = 0;
        CHECK(zs_tx.seal_mosh(1, pt.data(), pt.size(), pkt).ok());
        CHECK(zs_rx.open_mosh(pkt.data(), pkt.size(), rseq, out_pt).ok());
        ThreadAllocScope::reset_thread();
        {
            ThreadAllocScope scope;
            for (std::uint64_t s = 2; s <= 100; ++s) {
                CHECK(zs_tx.seal_mosh(s, pt.data(), pt.size(), pkt).ok());
                CHECK(zs_rx.open_mosh(pkt.data(), pkt.size(), rseq, out_pt).ok());
            }
        }
        CHECK(ThreadAllocScope::read_thread().count == 0);

        std::vector<std::uint8_t> lkey(32, 0x77);
        link::Aes256OcbCipher lc, ls;
        CHECK(link::Aes256OcbCipher::create(lkey, lc).ok());
        CHECK(link::Aes256OcbCipher::create(lkey, ls).ok());
        FixedRing lq_c2s, lq_s2c;
        link::Endpoint lep_c{"10.0.0.1", 41002}, lep_s{"10.0.0.2", 60002};
        BenchPort lp_c(lq_c2s, lq_s2c, lep_c), lp_s(lq_s2c, lq_c2s, lep_s);
        BenchClock lclk;
        link::SessionOptions lo_c, lo_s;
        link::MemoryEpochStore lo_c_epochs;
        lo_c.epochs = &lo_c_epochs;
        link::MemoryEpochStore lo_s_epochs;
        lo_s.epochs = &lo_s_epochs;
        lo_c.role = link::Role::client; lo_c.peer = lep_s; lo_c.pacing_ms = 1;
        lo_s.role = link::Role::server; lo_s.peer = lep_c; lo_s.pacing_ms = 1;
        link::Session lsc(lo_c, lc, lp_c, lclk), lss(lo_s, ls, lp_s, lclk);
        link::ChannelId lcid = 0;
        CHECK(lsc.open_channel("z", lcid).ok());
        std::array<std::uint8_t, 1200> lbuf{}; std::array<std::uint8_t, 1200> lrx{};
        for (int i = 0; i < 64; ++i) {
            (void)lsc.write_channel(lcid, lbuf.data(), lbuf.size());
            (void)lss.write_channel(lcid, lbuf.data(), 64);
            lclk.advance(1);
            CHECK(lsc.tick().ok() && lss.tick().ok());
            std::size_t g = 0;
            while (lss.read_channel(lcid, lrx.data(), lrx.size(), g).ok() && g > 0) {}
            while (lsc.read_channel(lcid, lrx.data(), lrx.size(), g).ok() && g > 0) {}
        }
        ThreadAllocScope::reset_thread();
        {
            ThreadAllocScope scope;
            for (int i = 0; i < 200; ++i) {
                CHECK(lsc.write_channel(lcid, lbuf.data(), 1200).ok());
                CHECK(lss.write_channel(lcid, lbuf.data(), 64).ok());
                lclk.advance(1);
                CHECK(lsc.tick().ok() && lss.tick().ok());
                std::size_t g = 0;
                while (lss.read_channel(lcid, lrx.data(), lrx.size(), g).ok() && g > 0) {}
                while (lsc.read_channel(lcid, lrx.data(), lrx.size(), g).ok() && g > 0) {}
            }
        }
        CHECK(ThreadAllocScope::read_thread().count == 0);
    }
    return check::finish("core_load_bench");
}
