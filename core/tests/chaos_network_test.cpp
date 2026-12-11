// Pillar 5: Rocketnet-Grade Adversarial UDP Network & Roaming Torture.
// Streams 64+ MiB of bidirectional multiplexed data across 16 concurrent named channels over real loopback
// UDP sockets routed through a hostile proxy injecting 50% random packet drop, OOO burst shuffling,
// 20x duplication/replay bursts, single-bit and multi-byte payload/header corruption, MTU fragmentation edges,
// rapid client UDP source-port rebinding (new UdpSocket every 20 ms, 50+ roams), and a 30-second tunnel blackout.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "link/link.h"
#include "platform/platform.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace nlink = nexus::core::link;

namespace {

void phase(const char* name) {
    std::printf("-- [chaos_network] %s\n", name);
    std::fflush(stdout);
}

void poll_nap(int& idle_spins, int us) {
#if defined(_WIN32)
    (void)us;
    if (++idle_spins < 512) {
        std::this_thread::yield();
    } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
#else
    (void)idle_spins;
    std::this_thread::sleep_for(std::chrono::microseconds(us));
#endif
}

#if !defined(_WIN32)
int count_open_fds() {
    int n = 0;
    for (int fd = 0; fd < 2048; ++fd) {
        if (::fcntl(fd, F_GETFD) >= 0) ++n;
    }
    return n;
}
#endif

class Sha256 {
public:
    void update(const void* data, std::size_t len) {
        const auto* p = static_cast<const std::uint8_t*>(data);
        total_bits_ += static_cast<std::uint64_t>(len) * 8u;
        while (len > 0) {
            const std::size_t take = std::min(len, 64 - buf_len_);
            std::memcpy(buf_ + buf_len_, p, take);
            buf_len_ += take;
            p += take;
            len -= take;
            if (buf_len_ == 64) {
                compress();
                buf_len_ = 0;
            }
        }
    }

    std::array<std::uint8_t, 32> digest() {
        buf_[buf_len_++] = 0x80;
        if (buf_len_ > 56) {
            while (buf_len_ < 64) buf_[buf_len_++] = 0;
            compress();
            buf_len_ = 0;
        }
        while (buf_len_ < 56) buf_[buf_len_++] = 0;
        for (int i = 7; i >= 0; --i) buf_[buf_len_++] = static_cast<std::uint8_t>((total_bits_ >> (i * 8)) & 0xffu);
        compress();
        std::array<std::uint8_t, 32> out{};
        for (int i = 0; i < 8; ++i) {
            out[static_cast<std::size_t>(i * 4 + 0)] = static_cast<std::uint8_t>((h_[i] >> 24) & 0xffu);
            out[static_cast<std::size_t>(i * 4 + 1)] = static_cast<std::uint8_t>((h_[i] >> 16) & 0xffu);
            out[static_cast<std::size_t>(i * 4 + 2)] = static_cast<std::uint8_t>((h_[i] >> 8) & 0xffu);
            out[static_cast<std::size_t>(i * 4 + 3)] = static_cast<std::uint8_t>(h_[i] & 0xffu);
        }
        return out;
    }

private:
    static std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void compress() {
        static constexpr std::uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
        };
        std::uint32_t w[64]{};
        for (int i = 0; i < 16; ++i) {
            w[i] = (std::uint32_t(buf_[i * 4]) << 24) | (std::uint32_t(buf_[i * 4 + 1]) << 16) |
                   (std::uint32_t(buf_[i * 4 + 2]) << 8) | std::uint32_t(buf_[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t t1 = h + s1 + ch + k[i] + w[i];
            const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = s0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h_[0] += a;
        h_[1] += b;
        h_[2] += c;
        h_[3] += d;
        h_[4] += e;
        h_[5] += f;
        h_[6] += g;
        h_[7] += h;
    }

    std::uint32_t h_[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                           0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    std::uint8_t buf_[64]{};
    std::size_t buf_len_ = 0;
    std::uint64_t total_bits_ = 0;
};

std::uint64_t splitmix64(std::uint64_t& x) {
    x += 0x9e3779b97f4a7c15ULL;
    std::uint64_t z = x;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

void fill_pattern(std::uint64_t seed, std::uint64_t offset, std::uint8_t* dst, std::size_t len) {
    std::size_t i = 0;
    while (i < len) {
        const std::uint64_t abs_off = offset + i;
        std::uint64_t s = seed ^ (abs_off & ~std::uint64_t{7});
        const std::uint64_t v = splitmix64(s);
        const std::size_t lane = static_cast<std::size_t>(abs_off & 7u);
        const std::size_t take = std::min<std::size_t>(8 - lane, len - i);
        for (std::size_t b = 0; b < take; ++b) {
            dst[i + b] = static_cast<std::uint8_t>((v >> ((lane + b) * 8u)) & 0xFFu);
        }
        i += take;
    }
}

std::array<std::uint8_t, 32> expected_stream_sha256(std::uint64_t seed, std::size_t total_bytes) {
    Sha256 h;
    std::vector<std::uint8_t> tmp(8192);
    std::size_t off = 0;
    while (off < total_bytes) {
        const std::size_t chunk = std::min(tmp.size(), total_bytes - off);
        fill_pattern(seed, off, tmp.data(), chunk);
        h.update(tmp.data(), chunk);
        off += chunk;
    }
    return h.digest();
}

// Wraps a real nlink::UdpSocket and supports live port rebinding mid-transfer.
class RoamingUdpTransport final : public nlink::DatagramTransport {
public:
    bool open_initial() {
        std::lock_guard<std::mutex> lock(mu_);
        return sock_.open_bound("127.0.0.1", 0).ok();
    }

    bool rebind() {
        nlink::UdpSocket fresh;
        if (!fresh.open_bound("127.0.0.1", 0).ok()) return false;
        std::lock_guard<std::mutex> lock(mu_);
        sock_ = std::move(fresh);
        ++rebinds_;
        return true;
    }

    std::uint64_t rebinds() const {
        std::lock_guard<std::mutex> lock(mu_);
        return rebinds_;
    }

    nlink::Status send(const nlink::Endpoint& to, const std::uint8_t* data, std::size_t size) override {
        std::lock_guard<std::mutex> lock(mu_);
        return sock_.send(to, data, size);
    }

    nlink::Status receive(nlink::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
        std::lock_guard<std::mutex> lock(mu_);
        return sock_.receive(from, out, got);
    }

private:
    mutable std::mutex mu_;
    nlink::UdpSocket sock_;
    std::uint64_t rebinds_ = 0;
};

struct ProxyStats {
    std::atomic<std::uint64_t> rx_c2s{0}, rx_s2c{0};
    std::atomic<std::uint64_t> dropped{0}, forwarded{0};
    std::atomic<std::uint64_t> dup_20x_bursts{0}, stale_replays{0}, corrupted_injected{0};
    std::atomic<std::uint64_t> client_ports_seen{0};
    std::atomic<bool> blackout{false};
};

// Hostile loopback UDP proxy: sits on real 127.0.0.1 UDP sockets between Client and Server.
// Maintains per-client-port forwarding UdpSockets so Server sees real source-port roams!
class HostileUdpProxy {
public:
    HostileUdpProxy(nlink::Endpoint server_ep, int drop_pct, bool enable_dups, bool enable_corrupt, bool enable_ooo)
        : server_ep_(std::move(server_ep)), drop_pct_(drop_pct), enable_dups_(enable_dups),
          enable_corrupt_(enable_corrupt), enable_ooo_(enable_ooo) {}

    ~HostileUdpProxy() { stop(); }

    bool start() {
        if (!c2p_.open_bound("127.0.0.1", 0).ok()) return false;
        if (!rogue_.open_bound("127.0.0.1", 0).ok()) return false;
        proxy_ep_ = {"127.0.0.1", c2p_.local_port()};
        stop_.store(false);
        thread_ = std::thread([this]() { run(); });
        return true;
    }

    void stop() {
        stop_.store(true);
        if (thread_.joinable()) thread_.join();
        c2p_.close();
        rogue_.close();
        fwd_ring_.clear();
    }

    nlink::Endpoint client_target() const { return proxy_ep_; }
    ProxyStats stats;

private:
    struct FwdSlot {
        std::uint64_t id = 0;
        nlink::Endpoint client_ep;
        nlink::UdpSocket sock;
    };
    struct QueuedPkt {
        std::uint64_t slot_id = 0;
        bool to_server = true;
        std::vector<std::uint8_t> data;
    };

    std::size_t find_slot_by_id(std::uint64_t id) const {
        for (std::size_t i = 0; i < fwd_ring_.size(); ++i) {
            if (fwd_ring_[i].id == id) return i;
        }
        return SIZE_MAX;
    }

    std::uint64_t slot_for_client(const nlink::Endpoint& ep) {
        for (const auto& s : fwd_ring_) {
            if (s.client_ep == ep) return s.id;
        }
        stats.client_ports_seen.fetch_add(1, std::memory_order_relaxed);
        nlink::UdpSocket s;
        (void)s.open_bound("127.0.0.1", 0);
        if (fwd_ring_.size() >= 32) {
            fwd_ring_.erase(fwd_ring_.begin());
        }
        const std::uint64_t sid = ++next_slot_id_;
        fwd_ring_.push_back({sid, ep, std::move(s)});
        return sid;
    }

    void flush_queue(std::vector<QueuedPkt>& q, std::uint64_t& rng) {
        if (q.empty()) return;
        if (enable_ooo_ && q.size() > 1) {
            for (std::size_t i = q.size() - 1; i > 0; --i) {
                const std::size_t j = static_cast<std::size_t>(splitmix64(rng) % (i + 1));
                std::swap(q[i], q[j]);
            }
        }
        for (const auto& p : q) {
            if (p.to_server) {
                const std::size_t idx = find_slot_by_id(p.slot_id);
                if (idx < fwd_ring_.size()) {
                    (void)fwd_ring_[idx].sock.send(server_ep_, p.data.data(), p.data.size());
                    stats.forwarded.fetch_add(1, std::memory_order_relaxed);
                }
            } else if (latest_client_.valid()) {
                (void)c2p_.send(latest_client_, p.data.data(), p.data.size());
                stats.forwarded.fetch_add(1, std::memory_order_relaxed);
            }
        }
        q.clear();
    }

    void inject_corruption(nlink::UdpSocket& sender, const nlink::Endpoint& dst, const std::vector<std::uint8_t>& pkt,
                           std::uint64_t& rng) {
        if (pkt.empty()) return;
        std::vector<std::uint8_t> bad = pkt;
        const std::uint64_t mode = splitmix64(rng) % 4;
        if (mode == 0) {
            // Single-bit flip in nonce / ciphertext / tag
            const std::size_t idx = static_cast<std::size_t>(splitmix64(rng) % bad.size());
            bad[idx] ^= static_cast<std::uint8_t>(1u << (splitmix64(rng) & 7u));
        } else if (mode == 1 && bad.size() > 8) {
            // Multi-byte payload/header corruption
            const std::size_t pos = static_cast<std::size_t>(splitmix64(rng) % (bad.size() - 4));
            for (std::size_t k = 0; k < 4; ++k) bad[pos + k] ^= static_cast<std::uint8_t>(0xA5u + k);
        } else if (mode == 2 && bad.size() > 6) {
            // Truncated header / tag
            bad.resize(std::max<std::size_t>(1, bad.size() / 3));
        } else {
            // Forged random garbage sent from an unauthenticated rogue port
            for (auto& b : bad) b = static_cast<std::uint8_t>(splitmix64(rng) & 0xFFu);
            (void)rogue_.send(dst, bad.data(), bad.size());
            stats.corrupted_injected.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        (void)sender.send(dst, bad.data(), bad.size());
        stats.corrupted_injected.fetch_add(1, std::memory_order_relaxed);
    }

    void run() {
        std::uint64_t rng = 0x5A17C0FFEE123456ULL;
        std::vector<QueuedPkt> ooo_q;
        std::deque<std::vector<std::uint8_t>> history_c2s, history_s2c;
        auto last_flush = std::chrono::steady_clock::now();
        std::uint64_t pkt_counter = 0;
        int proxy_idle = 0;

        while (!stop_.load(std::memory_order_relaxed)) {
            bool did_work = false;
            const bool is_blackout = stats.blackout.load(std::memory_order_relaxed);

            // 1. Drain C -> S
            for (int r = 0; r < 128; ++r) {
                nlink::Endpoint from;
                std::vector<std::uint8_t> pkt;
                bool got = false;
                if (!c2p_.receive(from, pkt, got).ok() || !got) break;
                did_work = true;
                stats.rx_c2s.fetch_add(1, std::memory_order_relaxed);
                latest_client_ = from;
                const std::uint64_t sid = slot_for_client(from);
                const std::size_t slot = find_slot_by_id(sid);
                if (is_blackout) {
                    stats.dropped.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                ++pkt_counter;
                if (static_cast<int>(splitmix64(rng) % 100) < drop_pct_) {
                    stats.dropped.fetch_add(1, std::memory_order_relaxed);
                    if (enable_corrupt_ && (pkt_counter % 7) == 0 && slot < fwd_ring_.size()) {
                        inject_corruption(fwd_ring_[slot].sock, server_ep_, pkt, rng);
                    }
                    continue;
                }
                if (history_c2s.size() >= 256) history_c2s.pop_front();
                history_c2s.push_back(pkt);
                ooo_q.push_back({sid, true, pkt});

                // 20x duplication + stale replay bursts!
                if (enable_dups_ && (pkt_counter % 23) == 0 && slot < fwd_ring_.size()) {
                    stats.dup_20x_bursts.fetch_add(1, std::memory_order_relaxed);
                    for (int d = 0; d < 20; ++d) {
                        (void)fwd_ring_[slot].sock.send(server_ep_, pkt.data(), pkt.size());
                    }
                    if (history_c2s.size() > 80) {
                        // Replay a stale packet from >64 sequences ago
                        const auto& stale = history_c2s.front();
                        for (int d = 0; d < 5; ++d) {
                            (void)fwd_ring_[slot].sock.send(server_ep_, stale.data(), stale.size());
                            stats.stale_replays.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                }
                if (enable_corrupt_ && (pkt_counter % 19) == 0 && slot < fwd_ring_.size()) {
                    inject_corruption(fwd_ring_[slot].sock, server_ep_, pkt, rng);
                }
            }

            // 2. Drain S -> C across active forwarding sockets
            for (std::size_t sidx = 0; sidx < fwd_ring_.size(); ++sidx) {
                for (int r = 0; r < 64; ++r) {
                    nlink::Endpoint from;
                    std::vector<std::uint8_t> pkt;
                    bool got = false;
                    if (!fwd_ring_[sidx].sock.receive(from, pkt, got).ok() || !got) break;
                    did_work = true;
                    stats.rx_s2c.fetch_add(1, std::memory_order_relaxed);
                    if (is_blackout) {
                        stats.dropped.fetch_add(1, std::memory_order_relaxed);
                        continue;
                    }
                    ++pkt_counter;
                    if (static_cast<int>(splitmix64(rng) % 100) < drop_pct_) {
                        stats.dropped.fetch_add(1, std::memory_order_relaxed);
                        if (enable_corrupt_ && (pkt_counter % 7) == 0 && latest_client_.valid()) {
                            inject_corruption(c2p_, latest_client_, pkt, rng);
                        }
                        continue;
                    }
                    if (history_s2c.size() >= 256) history_s2c.pop_front();
                    history_s2c.push_back(pkt);
                    ooo_q.push_back({0, false, pkt});

                    if (enable_dups_ && (pkt_counter % 23) == 0 && latest_client_.valid()) {
                        stats.dup_20x_bursts.fetch_add(1, std::memory_order_relaxed);
                        for (int d = 0; d < 20; ++d) {
                            (void)c2p_.send(latest_client_, pkt.data(), pkt.size());
                        }
                        if (history_s2c.size() > 80) {
                            const auto& stale = history_s2c.front();
                            for (int d = 0; d < 5; ++d) {
                                (void)c2p_.send(latest_client_, stale.data(), stale.size());
                                stats.stale_replays.fetch_add(1, std::memory_order_relaxed);
                            }
                        }
                    }
                    if (enable_corrupt_ && (pkt_counter % 19) == 0 && latest_client_.valid()) {
                        inject_corruption(c2p_, latest_client_, pkt, rng);
                    }
                }
            }

            const auto now = std::chrono::steady_clock::now();
            if (ooo_q.size() >= 6 ||
                (!ooo_q.empty() && std::chrono::duration_cast<std::chrono::milliseconds>(now - last_flush).count() >= 1)) {
                flush_queue(ooo_q, rng);
                last_flush = now;
            }
            if (!did_work) poll_nap(proxy_idle, 200); else proxy_idle = 0;
        }
    }

    nlink::Endpoint server_ep_, proxy_ep_, latest_client_;
    int drop_pct_;
    bool enable_dups_, enable_corrupt_, enable_ooo_;
    nlink::UdpSocket c2p_, rogue_;
    std::vector<FwdSlot> fwd_ring_;
    std::uint64_t next_slot_id_ = 0;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

struct DirectionReport {
    bool ok = false;
    std::vector<std::array<std::uint8_t, 32>> rx_sha256;
    std::uint64_t bytes_sent = 0;
    std::uint64_t bytes_recv = 0;
    std::size_t max_tx_pending = 0;
    std::size_t max_rx_readable = 0;
    bool saw_outage_enter = false;
    bool saw_outage_resume = false;
    std::uint64_t roams = 0;
    std::uint64_t replay_drops = 0;
    std::uint64_t auth_drops = 0;
};

struct ChaosConfig {
    std::size_t bytes_per_channel_dir = 2129920;  // 16 ch * 2 dirs * 2,129,920 = 68,157,440 B (65.0 MiB)
    std::size_t max_fragment_payload = 1100;
    std::size_t max_diff_bytes = 900;
    int drop_pct = 50;
    int blackout_ms = 30500;
    int outage_threshold_ms = 8000;
    int roam_interval_ms = 20;
    int timeout_ms = 240000;
    std::uint64_t min_roams = 50;
};

void run_bidirectional_chaos(const ChaosConfig& cfg, DirectionReport& client_rep, DirectionReport& server_rep) {
    constexpr int kChannels = 16;
    constexpr std::uint64_t kClientSeedBase = 0x11110000ULL;
    constexpr std::uint64_t kServerSeedBase = 0x22220000ULL;
    static constexpr std::size_t kEdgeSizes[] = {1, 15, 16, 17, 127, 511, 512, 1099, 1100, 1101, 1280, 1472, 2048, 4096, 8192};

    std::vector<std::uint8_t> key(32);
    for (std::size_t i = 0; i < 32; ++i) key[i] = static_cast<std::uint8_t>((i * 19u + 0x3Du) & 0xFFu);
    nlink::Aes256OcbCipher c_cipher, s_cipher;
    CHECK(nlink::Aes256OcbCipher::create(key, c_cipher).ok());
    CHECK(nlink::Aes256OcbCipher::create(key, s_cipher).ok());

    nlink::UdpSocket server_sock;
    CHECK(server_sock.open_bound("127.0.0.1", 0).ok());
    const nlink::Endpoint server_ep{"127.0.0.1", server_sock.local_port()};

    HostileUdpProxy proxy(server_ep, cfg.drop_pct, true, true, true);
    CHECK(proxy.start());

    RoamingUdpTransport client_tx;
    CHECK(client_tx.open_initial());

    nlink::SessionOptions c_opts;
    nlink::MemoryEpochStore c_opts_epochs;
    c_opts.epochs = &c_opts_epochs;
    c_opts.role = nlink::Role::client;
    c_opts.peer = proxy.client_target();
    c_opts.max_fragment_payload = cfg.max_fragment_payload;
    c_opts.max_diff_bytes = cfg.max_diff_bytes;
    c_opts.initial_rto_ms = 50;
    c_opts.max_rto_ms = 1000;
    c_opts.pacing_ms = 0;
    c_opts.heartbeat_ms = 100;
    c_opts.outage_threshold_ms = cfg.outage_threshold_ms;

    nlink::SessionOptions s_opts;
    nlink::MemoryEpochStore s_opts_epochs;
    s_opts.epochs = &s_opts_epochs;
    s_opts.role = nlink::Role::server;
    s_opts.max_fragment_payload = cfg.max_fragment_payload;
    s_opts.max_diff_bytes = cfg.max_diff_bytes;
    s_opts.initial_rto_ms = 50;
    s_opts.max_rto_ms = 1000;
    s_opts.pacing_ms = 0;
    s_opts.heartbeat_ms = 100;
    s_opts.outage_threshold_ms = cfg.outage_threshold_ms;

    nlink::Session client(c_opts, c_cipher, client_tx, nlink::system_clock());
    nlink::Session server(s_opts, s_cipher, server_sock, nlink::system_clock());

    std::vector<nlink::ChannelId> ch_ids(kChannels, 0);
    for (int i = 0; i < kChannels; ++i) {
        char name[32];
        std::snprintf(name, sizeof name, "chaos-ch-%02d", i);
        CHECK(client.open_channel(name, ch_ids[static_cast<std::size_t>(i)]).ok());
    }

    std::atomic<bool> stop_all{false};
    std::atomic<std::uint64_t> c_rx_total{0}, s_rx_total{0};
    std::atomic<bool> blackout_started{false}, blackout_done{cfg.blackout_ms <= 0};

    const auto start_tp = std::chrono::steady_clock::now();
    const auto hard_deadline = start_tp + std::chrono::milliseconds(cfg.timeout_ms);

    std::thread server_thread([&]() {
        std::vector<std::size_t> tx_off(kChannels, 0), rx_off(kChannels, 0);
        std::vector<std::size_t> edge_idx(kChannels, 0);
        std::vector<bool> tx_closed(kChannels, false), rx_eof(kChannels, false);
        std::vector<Sha256> rx_sha(kChannels);
        std::vector<std::uint8_t> io_buf(16384);
        bool all_done = false;
        bool prev_outage = false;
        int srv_idle = 0;

        while (!stop_all.load(std::memory_order_relaxed) && std::chrono::steady_clock::now() < hard_deadline) {
            const std::uint64_t s_tx0 = server.tx_seq(), s_rx0 = server.rx_highest_seq();
            if (!server.tick().ok()) break;
            const bool s_net_io = (server.tx_seq() != s_tx0 || server.rx_highest_seq() != s_rx0);
            if (server.in_outage()) {
                server_rep.saw_outage_enter = true;
                prev_outage = true;
            } else if (prev_outage) {
                server_rep.saw_outage_resume = true;
                prev_outage = false;
            }

            if (server.connected()) {
                bool progressed = false;
                for (int i = 0; i < kChannels; ++i) {
                    const nlink::ChannelId id = ch_ids[static_cast<std::size_t>(i)];
                    nlink::ChannelStatus st;
                    if (!server.channel_status(id, st)) continue;
                    server_rep.max_tx_pending = std::max(server_rep.max_tx_pending, st.tx_pending_bytes);
                    server_rep.max_rx_readable = std::max(server_rep.max_rx_readable, st.readable_bytes);

                    // Read incoming client->server bytes
                    if (!rx_eof[static_cast<std::size_t>(i)]) {
                        for (;;) {
                            std::size_t got = 0;
                            nlink::Status rs = server.read_channel(id, io_buf.data(), io_buf.size(), got);
                            if (rs.code == nlink::Code::closed) {
                                rx_eof[static_cast<std::size_t>(i)] = true;
                                break;
                            }
                            if (!rs.ok() || got == 0) break;
                            rx_sha[static_cast<std::size_t>(i)].update(io_buf.data(), got);
                            rx_off[static_cast<std::size_t>(i)] += got;
                            s_rx_total.fetch_add(got, std::memory_order_relaxed);
                            progressed = true;
                        }
                    }

                    // Write outgoing server->client bytes (keep queue strictly bounded <= 128 KiB)
                    if (!tx_closed[static_cast<std::size_t>(i)]) {
                        if (tx_off[static_cast<std::size_t>(i)] < cfg.bytes_per_channel_dir &&
                            st.tx_pending_bytes < 131072) {
                            const std::size_t rem = cfg.bytes_per_channel_dir - tx_off[static_cast<std::size_t>(i)];
                            const std::size_t esz = kEdgeSizes[(edge_idx[static_cast<std::size_t>(i)]++) %
                                                               (sizeof(kEdgeSizes) / sizeof(kEdgeSizes[0]))];
                            const std::size_t wlen = std::min(rem, esz);
                            fill_pattern(kServerSeedBase + static_cast<std::uint64_t>(i),
                                         tx_off[static_cast<std::size_t>(i)], io_buf.data(), wlen);
                            if (server.write_channel(id, io_buf.data(), wlen).ok()) {
                                tx_off[static_cast<std::size_t>(i)] += wlen;
                                server_rep.bytes_sent += wlen;
                                progressed = true;
                            }
                        } else if (tx_off[static_cast<std::size_t>(i)] == cfg.bytes_per_channel_dir) {
                            (void)server.close_channel(id);
                            tx_closed[static_cast<std::size_t>(i)] = true;
                            progressed = true;
                        }
                    }
                }

                all_done = true;
                for (int i = 0; i < kChannels; ++i) {
                    nlink::ChannelStatus st;
                    const std::size_t ci = static_cast<std::size_t>(i);
                    if (!server.channel_status(ch_ids[ci], st)) {  // retired: ended both ways, its end read (#1082 H-05)
                        if (rx_eof[ci] && tx_closed[ci]) continue;
                        all_done = false;
                        break;
                    }
                    if (!rx_eof[static_cast<std::size_t>(i)] ||
                        !tx_closed[static_cast<std::size_t>(i)] || st.tx_pending_bytes > 0 || st.readable_bytes > 0) {
                        all_done = false;
                        break;
                    }
                }
                if (all_done && server.tx_state_num() <= server.peer_acked_state()) break;
                if (!progressed && !s_net_io && server.in_outage()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                else if (!progressed && !s_net_io) poll_nap(srv_idle, 100);
                else srv_idle = 0;
            } else {
                poll_nap(srv_idle, 200);
            }
        }

        // Continue ticking briefly until client signals completion so final close ACKs propagate.
        while (!stop_all.load(std::memory_order_relaxed) && std::chrono::steady_clock::now() < hard_deadline) {
            (void)server.tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        server_rep.ok = all_done;
        server_rep.bytes_recv = s_rx_total.load();
        server_rep.roams = server.roams();
        server_rep.replay_drops = server.replay_drops();
        server_rep.auth_drops = server.auth_drops();
        server_rep.rx_sha256.resize(kChannels);
        for (int i = 0; i < kChannels; ++i) server_rep.rx_sha256[static_cast<std::size_t>(i)] = rx_sha[static_cast<std::size_t>(i)].digest();
    });

    // Client thread
    {
        std::vector<std::size_t> tx_off(kChannels, 0), rx_off(kChannels, 0);
        std::vector<std::size_t> edge_idx(kChannels, 0);
        std::vector<bool> tx_closed(kChannels, false), rx_eof(kChannels, false);
        std::vector<Sha256> rx_sha(kChannels);
        std::vector<std::uint8_t> io_buf(16384);
        bool all_done = false;
        bool prev_outage = false;
        auto last_roam = std::chrono::steady_clock::now();
        auto tx_since_rebind_tp = last_roam;
        auto blackout_end = std::chrono::steady_clock::time_point{};
        std::uint64_t tx_at_rebind = 0;
        bool port_sent_tx = false;
        int cli_idle = 0;

        while (std::chrono::steady_clock::now() < hard_deadline) {
            const auto now_tp = std::chrono::steady_clock::now();

            // Trigger 30-second tunnel restart blackout once both directions have transferred >= 8 MiB (or 15% of cfg)!
            const std::size_t trigger_bytes = std::min<std::size_t>(8u << 20, (cfg.bytes_per_channel_dir * kChannels) / 3);
            if (!blackout_started.load() && c_rx_total.load() >= trigger_bytes && s_rx_total.load() >= trigger_bytes) {
                blackout_started.store(true);
                if (cfg.blackout_ms > 0) {
                    std::printf("   entering %d ms Tailscale tunnel restart blackout (c_rx=%.2f MiB, s_rx=%.2f MiB)...\n",
                                cfg.blackout_ms, double(c_rx_total.load()) / (1024.0 * 1024.0),
                                double(s_rx_total.load()) / (1024.0 * 1024.0));
                    std::fflush(stdout);
                    proxy.stats.blackout.store(true);
                    blackout_end = now_tp + std::chrono::milliseconds(cfg.blackout_ms);
                }
            }
            if (blackout_started.load() && !blackout_done.load() && now_tp >= blackout_end) {
                proxy.stats.blackout.store(false);
                blackout_done.store(true);
                (void)client_tx.rebind();  // Also roam UDP port right as tunnel restarts!
                last_roam = now_tp;
                tx_at_rebind = client.tx_seq();
                port_sent_tx = false;
                std::printf("   tunnel blackout ended, resuming transfer on new UDP socket...\n");
                std::fflush(stdout);
            }

            // Track when the current socket has sent >= 3 packets (or any heartbeat when tail-draining) so it stays alive >= roam_ms!
            if (!port_sent_tx && client.tx_seq() >= tx_at_rebind + 3) {
                port_sent_tx = true;
                tx_since_rebind_tp = now_tp;
            }
            const bool in_blk = proxy.stats.blackout.load();
            const int roam_ms = in_blk ? 500 : cfg.roam_interval_ms;
            const auto roam_anchor = in_blk ? last_roam : tx_since_rebind_tp;
            if ((in_blk || port_sent_tx) &&
                std::chrono::duration_cast<std::chrono::milliseconds>(now_tp - roam_anchor).count() >= roam_ms) {
                (void)client_tx.rebind();
                last_roam = now_tp;
                tx_at_rebind = client.tx_seq();
                port_sent_tx = false;
            }

            const std::uint64_t c_tx0 = client.tx_seq(), c_rx0 = client.rx_highest_seq();
            if (!client.tick().ok()) break;
            const bool c_net_io = (client.tx_seq() != c_tx0 || client.rx_highest_seq() != c_rx0);
            if (client.in_outage()) {
                client_rep.saw_outage_enter = true;
                prev_outage = true;
            } else if (prev_outage) {
                client_rep.saw_outage_resume = true;
                prev_outage = false;
            }

            bool progressed = false;
            for (int i = 0; i < kChannels; ++i) {
                const nlink::ChannelId id = ch_ids[static_cast<std::size_t>(i)];
                nlink::ChannelStatus st;
                if (!client.channel_status(id, st)) continue;
                client_rep.max_tx_pending = std::max(client_rep.max_tx_pending, st.tx_pending_bytes);
                client_rep.max_rx_readable = std::max(client_rep.max_rx_readable, st.readable_bytes);

                // Read incoming server->client bytes
                if (!rx_eof[static_cast<std::size_t>(i)]) {
                    for (;;) {
                        std::size_t got = 0;
                        nlink::Status rs = client.read_channel(id, io_buf.data(), io_buf.size(), got);
                        if (rs.code == nlink::Code::closed) {
                            rx_eof[static_cast<std::size_t>(i)] = true;
                            break;
                        }
                        if (!rs.ok() || got == 0) break;
                        rx_sha[static_cast<std::size_t>(i)].update(io_buf.data(), got);
                        rx_off[static_cast<std::size_t>(i)] += got;
                        c_rx_total.fetch_add(got, std::memory_order_relaxed);
                        progressed = true;
                    }
                }

                // Write outgoing client->server bytes (keep queue strictly bounded <= 128 KiB)
                if (!tx_closed[static_cast<std::size_t>(i)]) {
                    if (tx_off[static_cast<std::size_t>(i)] < cfg.bytes_per_channel_dir &&
                        st.tx_pending_bytes < 131072) {
                        const std::size_t rem = cfg.bytes_per_channel_dir - tx_off[static_cast<std::size_t>(i)];
                        const std::size_t esz = kEdgeSizes[(edge_idx[static_cast<std::size_t>(i)]++) %
                                                           (sizeof(kEdgeSizes) / sizeof(kEdgeSizes[0]))];
                        const std::size_t wlen = std::min(rem, esz);
                        fill_pattern(kClientSeedBase + static_cast<std::uint64_t>(i),
                                     tx_off[static_cast<std::size_t>(i)], io_buf.data(), wlen);
                        if (client.write_channel(id, io_buf.data(), wlen).ok()) {
                            tx_off[static_cast<std::size_t>(i)] += wlen;
                            client_rep.bytes_sent += wlen;
                            progressed = true;
                        }
                    } else if (tx_off[static_cast<std::size_t>(i)] == cfg.bytes_per_channel_dir) {
                        (void)client.close_channel(id);
                        tx_closed[static_cast<std::size_t>(i)] = true;
                        progressed = true;
                    }
                }
            }

            all_done = blackout_done.load();
            if (all_done) {
                for (int i = 0; i < kChannels; ++i) {
                    nlink::ChannelStatus st;
                    const std::size_t ci = static_cast<std::size_t>(i);
                    if (!client.channel_status(ch_ids[ci], st)) {  // retired: ended both ways, its end read (#1082 H-05)
                        if (rx_eof[ci] && tx_closed[ci]) continue;
                        all_done = false;
                        break;
                    }
                    if (!rx_eof[static_cast<std::size_t>(i)] ||
                        !tx_closed[static_cast<std::size_t>(i)] || st.tx_pending_bytes > 0 || st.readable_bytes > 0) {
                        all_done = false;
                        break;
                    }
                }
            }
            if (all_done && client.tx_state_num() <= client.peer_acked_state()) break;
            if (!progressed && !c_net_io && proxy.stats.blackout.load()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            else if (!progressed && !c_net_io) poll_nap(cli_idle, 100);
            else cli_idle = 0;
        }

        // Pump briefly so peer receives final ACKs cleanly
        const auto drain_end = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
        while (std::chrono::steady_clock::now() < drain_end) {
            (void)client.tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        client_rep.ok = all_done;
        client_rep.bytes_recv = c_rx_total.load();
        client_rep.roams = client_tx.rebinds();
        client_rep.replay_drops = client.replay_drops();
        client_rep.auth_drops = client.auth_drops();
        client_rep.rx_sha256.resize(kChannels);
        for (int i = 0; i < kChannels; ++i) client_rep.rx_sha256[static_cast<std::size_t>(i)] = rx_sha[static_cast<std::size_t>(i)].digest();
    }

    stop_all.store(true);
    server_thread.join();
    if (!client_rep.ok || !server_rep.ok) {
        std::printf("   [DIAG] cli(tx_seq=%llu rx_seq=%llu tx_st=%llu rx_st=%llu peer_ack=%llu rto=%lld srtt=%lld outage=%d peer=%s)\n",
                    static_cast<unsigned long long>(client.tx_seq()), static_cast<unsigned long long>(client.rx_highest_seq()),
                    static_cast<unsigned long long>(client.tx_state_num()), static_cast<unsigned long long>(client.rx_state_num()),
                    static_cast<unsigned long long>(client.peer_acked_state()), static_cast<long long>(client.rto_ms()),
                    static_cast<long long>(client.srtt_ms()), client.in_outage() ? 1 : 0, client.peer().text().c_str());
        std::printf("   [DIAG] srv(tx_seq=%llu rx_seq=%llu tx_st=%llu rx_st=%llu peer_ack=%llu rto=%lld srtt=%lld outage=%d peer=%s)\n",
                    static_cast<unsigned long long>(server.tx_seq()), static_cast<unsigned long long>(server.rx_highest_seq()),
                    static_cast<unsigned long long>(server.tx_state_num()), static_cast<unsigned long long>(server.rx_state_num()),
                    static_cast<unsigned long long>(server.peer_acked_state()), static_cast<long long>(server.rto_ms()),
                    static_cast<long long>(server.srtt_ms()), server.in_outage() ? 1 : 0, server.peer().text().c_str());
        std::fflush(stdout);
    }
    proxy.stop();
    server_sock.close();

    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_tp).count();
    std::printf("   elapsed=%.2fs c_sent=%llu s_sent=%llu roams=%llu(srv)/%llu(cli) "
                "auth_drops=%llu/%llu replay_drops=%llu/%llu proxy(fwd=%llu drop=%llu dup20=%llu stale=%llu corrupt=%llu)\n",
                secs, static_cast<unsigned long long>(client_rep.bytes_sent),
                static_cast<unsigned long long>(server_rep.bytes_sent),
                static_cast<unsigned long long>(server_rep.roams), static_cast<unsigned long long>(client_rep.roams),
                static_cast<unsigned long long>(client_rep.auth_drops), static_cast<unsigned long long>(server_rep.auth_drops),
                static_cast<unsigned long long>(client_rep.replay_drops), static_cast<unsigned long long>(server_rep.replay_drops),
                static_cast<unsigned long long>(proxy.stats.forwarded.load()),
                static_cast<unsigned long long>(proxy.stats.dropped.load()),
                static_cast<unsigned long long>(proxy.stats.dup_20x_bursts.load()),
                static_cast<unsigned long long>(proxy.stats.stale_replays.load()),
                static_cast<unsigned long long>(proxy.stats.corrupted_injected.load()));

    // Verify exact 32x SHA-256 digests + zero accepted forgeries/replays + bounded queues!
    CHECK(client_rep.ok);
    CHECK(server_rep.ok);
    CHECK(client_rep.bytes_sent == cfg.bytes_per_channel_dir * kChannels);
    CHECK(server_rep.bytes_sent == cfg.bytes_per_channel_dir * kChannels);
    CHECK(client_rep.bytes_recv == cfg.bytes_per_channel_dir * kChannels);
    CHECK(server_rep.bytes_recv == cfg.bytes_per_channel_dir * kChannels);
    CHECK(server_rep.roams >= cfg.min_roams);
    CHECK(client_rep.auth_drops > 0 && server_rep.auth_drops > 0);
    CHECK(client_rep.replay_drops > 0 && server_rep.replay_drops > 0);
    CHECK(client_rep.max_tx_pending <= c_opts.tx_queue_limit);
    CHECK(server_rep.max_tx_pending <= s_opts.tx_queue_limit);
    CHECK(client_rep.max_rx_readable <= c_opts.rx_window_bytes);
    CHECK(server_rep.max_rx_readable <= s_opts.rx_window_bytes);
    if (cfg.blackout_ms > cfg.outage_threshold_ms + 400) {
        CHECK(client_rep.saw_outage_enter && client_rep.saw_outage_resume);
        CHECK(server_rep.saw_outage_enter && server_rep.saw_outage_resume);
    }

    for (int i = 0; i < kChannels; ++i) {
        const auto exp_c2s = expected_stream_sha256(kClientSeedBase + static_cast<std::uint64_t>(i), cfg.bytes_per_channel_dir);
        const auto exp_s2c = expected_stream_sha256(kServerSeedBase + static_cast<std::uint64_t>(i), cfg.bytes_per_channel_dir);
        CHECK(server_rep.rx_sha256[static_cast<std::size_t>(i)] == exp_c2s);
        CHECK(client_rep.rx_sha256[static_cast<std::size_t>(i)] == exp_s2c);
    }
}

void test_64mib_adversarial_gauntlet(bool quick) {
    phase(quick ? "1. 1 MiB Quick Bidirectional 16-Channel Chaos (50% drop, OOO, 20x replay, corrupt, 20ms roams, 1.1s outage)"
                : "1. 65 MiB Bidirectional 16-Channel Loopback Chaos (50% drop, OOO, 20x replay, corrupt, 20ms roams, 30s outage)");
    ChaosConfig cfg;
    cfg.bytes_per_channel_dir = quick ? 32768u : 2129920u;
    cfg.max_fragment_payload = 1200;
    cfg.max_diff_bytes = 960;
    cfg.drop_pct = 50;
    cfg.blackout_ms = quick ? 1100 : 30500;
    cfg.outage_threshold_ms = quick ? 500 : 8000;
    cfg.roam_interval_ms = 20;
    cfg.min_roams = quick ? 8 : 50;
    cfg.timeout_ms = quick ? 60000 : 1200000;

    DirectionReport c_rep, s_rep;
    run_bidirectional_chaos(cfg, c_rep, s_rep);
}

void test_mtu_fragmentation_edges(bool quick) {
    phase("2. MTU Multi-Fragmentation Edge Torture (max_frag=512, max_diff=3584 -> 7-8 fragments/msg under loss/OOO/roam)");
    ChaosConfig cfg;
    cfg.bytes_per_channel_dir = quick ? 32768u : 65536u;
    cfg.max_fragment_payload = 512;
    cfg.max_diff_bytes = 3584;
    cfg.drop_pct = 8;   // 8% per fragment -> ~49% multi-fragment packet loss across 8 fragments!
    cfg.blackout_ms = 0;
    cfg.roam_interval_ms = 20;
    cfg.min_roams = 5;
    cfg.timeout_ms = 120000;

    DirectionReport c_rep, s_rep;
    run_bidirectional_chaos(cfg, c_rep, s_rep);
}

}  // namespace

int main(int argc, char** argv) {
    const bool quick = (argc > 1 && std::string(argv[1]) == "--quick");
#if !defined(_WIN32)
    const int base_fds = count_open_fds();
    struct rusage ru_before {};
    ::getrusage(RUSAGE_SELF, &ru_before);
#endif
    test_64mib_adversarial_gauntlet(quick);
    test_mtu_fragmentation_edges(quick);
#if !defined(_WIN32)
    struct rusage ru_after {};
    ::getrusage(RUSAGE_SELF, &ru_after);
    std::printf("-- [chaos_network] maxrss_before=%ld maxrss_after=%ld fds=%d/%d\n",
                ru_before.ru_maxrss, ru_after.ru_maxrss, base_fds, count_open_fds());
    CHECK(count_open_fds() == base_fds);
#endif
    return check::finish("chaos_network_test");
}
