// Kernel Squad 7 Win32 & Cross-OS Kernel Physics Torture Tests:
//   1. UDP closed-port -> open listener -> queued-ICMP drain (SIO_UDP_CONNRESET / WSAECONNRESET / ECONNREFUSED)
//   2. Full-duplex 4 MiB each way + mid-stream bidirectional send_handle/recv_handle (local_pair, Listener, cross-process)
//   3. Concurrent multi-thread Process::spawn verifying zero cross-child handle leakage + empty environment block
//   4. 16-process concurrent Lock + durable_replace + lock-free read_file contention hammer
//   5. UTF-8 paths + rapid stdout tail before child exit (read_pipe_deadline)
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "link/link.h"
#include "platform/platform.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

using namespace nexus::core::platform;
namespace lnk = nexus::core::link;
namespace fs = std::filesystem;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

std::string self;

#if defined(_WIN32)
std::string endpoint(const std::string& tag) {
    return "nexus-core-torture-" + std::to_string(GetCurrentProcessId()) + "-" + tag;
}
#else
std::string endpoint(const std::string& tag) { return "work/" + tag + ".sock"; }
#endif

std::uint8_t pattern_byte(std::uint64_t seed, std::size_t index) {
    std::uint64_t x = seed ^ (static_cast<std::uint64_t>(index) * 0x9E3779B97F4A7C15ULL);
    x ^= (x >> 30);
    x *= 0xBF58476D1CE4E5B9ULL;
    x ^= (x >> 27);
    return static_cast<std::uint8_t>(x & 0xFFU);
}

bool read_exact_checked(const Handle& h, std::size_t total, std::uint64_t seed, std::size_t offset_base, std::string& err) {
    std::vector<std::uint8_t> buf(65536);
    std::size_t done = 0;
    while (done < total) {
        std::size_t want = std::min<std::size_t>(buf.size(), total - done);
        std::size_t got = 0;
        Status s = read_some(h, buf.data(), want, got);
        if (!s.ok()) {
            err = "read_some failed: " + s.what;
            return false;
        }
        if (got == 0) {
            err = "unexpected EOF after " + std::to_string(done) + " of " + std::to_string(total) + " bytes";
            return false;
        }
        for (std::size_t i = 0; i < got; ++i) {
            std::uint8_t want_b = pattern_byte(seed, offset_base + done + i);
            if (buf[i] != want_b) {
                err = "byte mismatch at offset " + std::to_string(offset_base + done + i);
                return false;
            }
        }
        done += got;
    }
    return true;
}

bool write_chunked_pattern(const Handle& h, std::size_t total, std::uint64_t seed, std::size_t offset_base, std::string& err) {
    static const std::size_t kSteps[] = {17, 1023, 65537, 131071, 4093};
    std::vector<std::uint8_t> buf(131071);
    std::size_t done = 0;
    std::size_t step_idx = 0;
    while (done < total) {
        std::size_t chunk = std::min<std::size_t>(kSteps[step_idx % 5], total - done);
        ++step_idx;
        for (std::size_t i = 0; i < chunk; ++i) buf[i] = pattern_byte(seed, offset_base + done + i);
        Status s = write_all(h, buf.data(), chunk);
        if (!s.ok()) {
            err = "write_all failed: " + s.what;
            return false;
        }
        done += chunk;
    }
    return true;
}

bool drain_to_string(const Handle& h, std::string& out) {
    out.clear();
    char buf[512];
    for (;;) {
        std::size_t got = 0;
        Status s = read_some(h, buf, sizeof(buf), got);
        if (!s.ok()) return false;
        if (got == 0) return true;
        out.append(buf, got);
    }
}

void write_std_out(const char* text) {
#if defined(_WIN32)
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h != nullptr && h != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;
        WriteFile(h, text, static_cast<DWORD>(std::strlen(text)), &wrote, nullptr);
    }
#else
    std::size_t len = std::strlen(text);
    std::size_t done = 0;
    while (done < len) {
        ssize_t n = ::write(1, text + done, len - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        done += static_cast<std::size_t>(n);
    }
#endif
}

void wait_stdin_eof() {
    char buf[128];
#if defined(_WIN32)
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD n = 0;
    while (h != nullptr && h != INVALID_HANDLE_VALUE && ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0) {
    }
#else
    while (::read(0, buf, sizeof(buf)) > 0) {
    }
#endif
}

int run_child_mode(int argc, char** argv) {
    if (argc < 3 || std::strcmp(argv[1], "torture") != 0) return -1;
    const std::string mode = argv[2];

    if (mode == "env-empty") {
        std::vector<std::string> entries = environment_entries();
        write_std_out(entries.empty() ? "EMPTY_ENV\n" : ("NONEMPTY:" + std::to_string(entries.size()) + "\n").c_str());
        return entries.empty() ? 0 : 12;
    }

    if (mode == "pipe-tail") {
        // Flush deterministic tail right before immediate exit (tests read_pipe_deadline tail drain on Windows).
        write_std_out("TAIL_PAYLOAD_LINE_1\nTAIL_PAYLOAD_LINE_2\n");
        return 0;
    }

    if (mode == "leak-quick") {
        if (argc > 3) {
            std::string line = std::string(argv[3]) + "\n";
            write_std_out(line.c_str());
        }
        return 0;
    }

    if (mode == "leak-sleep") {
#if defined(_WIN32)
        // Sleep until stdin pipe closes or parent kills us.
        wait_stdin_eof();
#else
        std::string fds;
        for (int fd = 0; fd < 512; ++fd) {
            if (::fcntl(fd, F_GETFD) >= 0) fds += (fds.empty() ? "" : ",") + std::to_string(fd);
        }
        fds += "\n";
        write_std_out(fds.c_str());
        wait_stdin_eof();
#endif
        return 0;
    }

    if (mode == "ipc") {
        if (argc < 4) return 20;
        const std::string ep = argv[3];
        Handle client;
        if (!connect_local(ep, client).ok()) return 21;
        constexpr std::size_t kHalf = 256 * 1024;
        Handle tag_a, tag_b;
        if (!local_pair(tag_a, tag_b).ok()) return 22;

        std::string werr, rerr;
        bool wok = false, rok = false;
        Handle recv_from_parent;

        std::thread writer([&] {
            if (!write_chunked_pattern(client, kHalf, 0xC11EULL, 0, werr)) return;
            Status sh = send_handle(client, tag_b.get());
            if (!sh.ok()) {
                werr = sh.what;
                return;
            }
            tag_b.reset();
            if (!write_chunked_pattern(client, kHalf, 0xC11EULL, kHalf, werr)) return;
            wok = true;
        });

        std::thread reader([&] {
            if (!read_exact_checked(client, kHalf, 0x5E2FULL, 0, rerr)) return;
            Status rh = recv_handle(client, recv_from_parent);
            if (!rh.ok()) {
                rerr = rh.what;
                return;
            }
            if (!read_exact_checked(client, kHalf, 0x5E2FULL, kHalf, rerr)) return;
            rok = true;
        });

        writer.join();
        reader.join();
        if (!wok || !rok) {
            std::fprintf(stderr, "child ipc failed: w=%s r=%s\n", werr.c_str(), rerr.c_str());
            return 23;
        }
        if (!write_all(recv_from_parent, "FROM_CHILD_H", 12).ok()) return 24;
        std::string got_tok;
        char buf[32];
        while (got_tok.size() < 13) {
            std::size_t got = 0;
            if (!read_some(tag_a, buf, 13 - got_tok.size(), got).ok() || got == 0) break;
            got_tok.append(buf, got);
        }
        return got_tok == "FROM_PARENT_H" ? 0 : 25;
    }

    if (mode == "hammer") {
        if (argc < 6) return 30;
        const std::string work_dir = argv[3];
        const int worker_id = std::atoi(argv[4]);
        const int target_updates = std::atoi(argv[5]);
        const std::string lock_path = work_dir + "/hammer.lock";
        const std::string data_path = work_dir + "/hammer.dat";

        int updates = 0;
        for (int spin = 0; spin < 20000 && updates < target_updates; ++spin) {
            Lock lock;
            Status ls = Lock::try_acquire(lock_path, lock);
            if (ls.code == Code::busy) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            if (!ls.ok()) {
                std::fprintf(stderr, "hammer worker %d Lock unexpected error: %s\n", worker_id, ls.what.c_str());
                return 31;
            }
            std::string cur;
            Status rs = read_file(data_path, 4096, cur);
            if (!rs.ok()) {
                std::fprintf(stderr, "hammer worker %d read_file failed: %s\n", worker_id, rs.what.c_str());
                return 32;
            }
            unsigned long long gen = 0, pid = 0, checksum = 0;
            if (std::sscanf(cur.c_str(), "gen=%llu;pid=%llu;sum=%llu;", &gen, &pid, &checksum) != 3 ||
                checksum != (gen * 1315423911ULL + pid * 2654435761ULL)) {
                std::fprintf(stderr, "hammer worker %d torn data: '%s'\n", worker_id, cur.c_str());
                return 33;
            }
            unsigned long long next_gen = gen + 1;
            unsigned long long next_pid = static_cast<unsigned long long>(worker_id + 1);
            unsigned long long next_sum = next_gen * 1315423911ULL + next_pid * 2654435761ULL;
            std::string next = "gen=" + std::to_string(next_gen) + ";pid=" + std::to_string(next_pid) +
                               ";sum=" + std::to_string(next_sum) + ";";
            Status ws = durable_replace(data_path, next.data(), next.size());
            if (!ws.ok()) {
                std::fprintf(stderr, "hammer worker %d durable_replace failed: %s\n", worker_id, ws.what.c_str());
                return 34;
            }
            std::string verify;
            if (!read_file(data_path, 4096, verify).ok() || verify != next) {
                std::fprintf(stderr, "hammer worker %d read-back mismatch\n", worker_id);
                return 35;
            }
            lock.release();
            ++updates;
        }
        return updates == target_updates ? 0 : 36;
    }

    if (mode == "hammer-reader") {
        if (argc < 5) return 40;
        const std::string data_path = argv[3];
        const int reads = std::atoi(argv[4]);
        for (int i = 0; i < reads; ++i) {
            std::string cur;
            Status rs = read_file(data_path, 4096, cur);
            if (!rs.ok()) {
                std::fprintf(stderr, "hammer reader failed on iter %d: %s\n", i, rs.what.c_str());
                return 41;
            }
            unsigned long long gen = 0, pid = 0, checksum = 0;
            if (std::sscanf(cur.c_str(), "gen=%llu;pid=%llu;sum=%llu;", &gen, &pid, &checksum) != 3 ||
                checksum != (gen * 1315423911ULL + pid * 2654435761ULL)) {
                std::fprintf(stderr, "hammer reader saw torn data: '%s'\n", cur.c_str());
                return 42;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return 0;
    }

    if (mode == "c02-rogue") {
        // Rogue candidate app bypasses send_handle and writes raw forged 'H' + integer handle values onto pipe:
        // argv[3] = endpoint, argv[4] = parent's protected handle integer (e.g., boot.lock / guard handle), argv[5] = parent's listener/job value.
        if (argc < 6) return 50;
        Handle client;
        if (!connect_local(argv[3], client).ok()) return 51;
        auto send_raw_handle_bytes = [&](std::uint64_t val) {
            unsigned char msg[9];
            msg[0] = 'H';
            std::memcpy(msg + 1, &val, sizeof(val));
            return write_all(client, msg, sizeof(msg)).ok();
        };
        const std::uint64_t target1 = static_cast<std::uint64_t>(std::strtoull(argv[4], nullptr, 10));
        const std::uint64_t target2 = static_cast<std::uint64_t>(std::strtoull(argv[5], nullptr, 10));
        // 1. Send parent's exact guard handle value.
        if (!send_raw_handle_bytes(target1)) return 52;
        // 2. Send parent's second protected handle value.
        if (!send_raw_handle_bytes(target2)) return 53;
        // 3. Create an actual handle inside the rogue child (which on Win32 can even occupy a small integer handle slot!)
        // and write its raw handle integer directly without send_handle.
        Handle dummy_a, dummy_b;
        if (!local_pair(dummy_a, dummy_b).ok()) return 54;
        if (!send_raw_handle_bytes(static_cast<std::uint64_t>(dummy_a.get()))) return 55;
        // 4. Send pseudo-handle (-1) and null (0).
        if (!send_raw_handle_bytes(static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)))) return 56;
        if (!send_raw_handle_bytes(0ULL)) return 57;
        wait_stdin_eof();
        return 0;
    }

    if (mode == "drop-without-recv") {
        if (argc < 4) return 60;
        Handle conn;
        if (!connect_local(argv[3], conn).ok()) return 61;
        wait_stdin_eof();
        conn.reset();  // deliberately disconnect without calling recv_handle
        return 0;
    }

    return 99;
}

// 1. UDP closed-port -> open listener -> receive + queued-ICMP tolerance.
void torture_udp_connreset_and_drain() {
    lnk::UdpSocket probe;
    CHECK(probe.open_bound("127.0.0.1", 0).ok());
    const std::uint16_t closed_port = probe.local_port();
    CHECK(closed_port != 0);
    probe.close();

    lnk::UdpSocket client;
    CHECK(client.open_bound("127.0.0.1", 0).ok());
    const lnk::Endpoint dead_ep{"127.0.0.1", closed_port};

    // Send 8 datagrams into the closed port; on Win32 without <mswsock.h>/SIO_UDP_CONNRESET,
    // ICMP Port Unreachable kills the very next recvfrom() with WSAECONNRESET (10054).
    for (int i = 0; i < 8; ++i) {
        const std::uint8_t msg[4] = {'D', 'E', 'A', static_cast<std::uint8_t>('0' + i)};
        CHECK(client.send(dead_ep, msg, sizeof(msg)).ok());
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    lnk::Endpoint from;
    std::vector<std::uint8_t> pkt;
    bool got = true;
    for (int i = 0; i < 4; ++i) {
        lnk::Status rs = client.receive(from, pkt, got);
        CHECK(rs.ok());
        CHECK(!got);
    }

    // Now start a live server on the previously-closed port (or fresh port if OS transiently took it),
    // PLUS keep a real peer packet queued while firing dead-port sends to verify zero queued-packet starvation.
    lnk::UdpSocket server;
    lnk::Status bs = server.open_bound("127.0.0.1", closed_port);
    if (!bs.ok()) bs = server.open_bound("127.0.0.1", 0);
    CHECK(bs.ok());
    const lnk::Endpoint srv_ep{"127.0.0.1", server.local_port()};

    const std::string hello = "after-icmp-reset";
    CHECK(client.send(srv_ep, reinterpret_cast<const std::uint8_t*>(hello.data()), hello.size()).ok());

    std::string srv_got;
    for (int i = 0; i < 100 && srv_got.empty(); ++i) {
        bool s_got = false;
        CHECK(server.receive(from, pkt, s_got).ok());
        if (s_got) {
            srv_got.assign(reinterpret_cast<const char*>(pkt.data()), pkt.size());
            const std::string reply = "pong-after-icmp";
            CHECK(server.send(from, reinterpret_cast<const std::uint8_t*>(reply.data()), reply.size()).ok());
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    CHECK(srv_got == hello);

    // Fire another dead-port packet right alongside receiving server's reply.
    lnk::UdpSocket other_closed;
    CHECK(other_closed.open_bound("127.0.0.1", 0).ok());
    const std::uint16_t dead2 = other_closed.local_port();
    other_closed.close();
    const std::uint8_t ping = 0x5A;
    CHECK(client.send({"127.0.0.1", dead2}, &ping, 1).ok());

    std::string cli_got;
    for (int i = 0; i < 100 && cli_got.empty(); ++i) {
        bool c_got = false;
        lnk::Status rs = client.receive(from, pkt, c_got);
        CHECK(rs.ok());
        if (c_got) cli_got.assign(reinterpret_cast<const char*>(pkt.data()), pkt.size());
        else std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(cli_got == "pong-after-icmp");

    // Verify a full encrypted Session works cleanly across this exact client socket after closed-port sends.
    std::vector<std::uint8_t> key(32, 0x3C);
    lnk::Aes256OcbCipher c_cipher, s_cipher;
    CHECK(lnk::Aes256OcbCipher::create(key, c_cipher).ok());
    CHECK(lnk::Aes256OcbCipher::create(key, s_cipher).ok());
    lnk::SessionOptions co, so;
    co.role = lnk::Role::client;
    co.peer = srv_ep;
    co.initial_rto_ms = 25;
    co.max_rto_ms = 100;
    so = co;
    so.role = lnk::Role::server;
    so.peer = lnk::Endpoint{};
    lnk::Session c_sess(co, c_cipher, client, lnk::system_clock());
    lnk::Session s_sess(so, s_cipher, server, lnk::system_clock());
    lnk::ChannelId ch = 0;
    CHECK(c_sess.open_channel("torture", ch).ok());
    CHECK(c_sess.write_channel(ch, "survived-reset", 14).ok());
    std::string s_stream;
    for (int i = 0; i < 60 && s_stream.size() < 14; ++i) {
        CHECK(c_sess.tick().ok());
        CHECK(s_sess.tick().ok());
        if (!s_sess.channels().empty()) {
            std::string part;
            CHECK(s_sess.read_channel_string(ch, 64, part).ok());
            s_stream += part;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(s_stream == "survived-reset");
}

// 2. Simultaneous full-duplex 4 MiB each way + send_handle/recv_handle on Listener, local_pair, and child process.
void torture_full_duplex_and_handles() {
    // 2A: Listener <-> connect_local (BOTH overlapped on Win32): 4 concurrent threads, 4 MiB each way + handles both ways.
    const std::string ep = endpoint("duplex4m");
    Listener listener;
    CHECK_OK(Listener::listen(ep, listener));
    Handle client, server;
    CHECK_OK(connect_local(ep, client));
    CHECK_OK(listener.accept(server));

    constexpr std::size_t kHalf = 2 * 1024 * 1024;
    Handle tok_s1, tok_s2, tok_c1, tok_c2;
    CHECK_OK(local_pair(tok_s1, tok_s2));
    CHECK_OK(local_pair(tok_c1, tok_c2));

    Handle recv_on_client, recv_on_server;
    std::string err_sw, err_sr, err_cw, err_cr;
    bool ok_sw = false, ok_sr = false, ok_cw = false, ok_cr = false;

    std::thread sw([&] {
        if (!write_chunked_pattern(server, kHalf, 0xAAAA1111ULL, 0, err_sw)) return;
        Status sh = send_handle(server, tok_s2.get());
        if (!sh.ok()) { err_sw = sh.what; return; }
        tok_s2.reset();
        if (!write_chunked_pattern(server, kHalf, 0xAAAA1111ULL, kHalf, err_sw)) return;
        ok_sw = true;
    });
    std::thread sr([&] {
        if (!read_exact_checked(server, kHalf, 0xBBBB2222ULL, 0, err_sr)) return;
        Status rh = recv_handle(server, recv_on_server);
        if (!rh.ok()) { err_sr = rh.what; return; }
        if (!read_exact_checked(server, kHalf, 0xBBBB2222ULL, kHalf, err_sr)) return;
        ok_sr = true;
    });
    std::thread cw([&] {
        if (!write_chunked_pattern(client, kHalf, 0xBBBB2222ULL, 0, err_cw)) return;
        Status sh = send_handle(client, tok_c2.get());
        if (!sh.ok()) { err_cw = sh.what; return; }
        tok_c2.reset();
        if (!write_chunked_pattern(client, kHalf, 0xBBBB2222ULL, kHalf, err_cw)) return;
        ok_cw = true;
    });
    std::thread cr([&] {
        if (!read_exact_checked(client, kHalf, 0xAAAA1111ULL, 0, err_cr)) return;
        Status rh = recv_handle(client, recv_on_client);
        if (!rh.ok()) { err_cr = rh.what; return; }
        if (!read_exact_checked(client, kHalf, 0xAAAA1111ULL, kHalf, err_cr)) return;
        ok_cr = true;
    });

    sw.join();
    sr.join();
    cw.join();
    cr.join();
    CHECK(ok_sw); if (!ok_sw) std::fprintf(stderr, "sw: %s\n", err_sw.c_str());
    CHECK(ok_sr); if (!ok_sr) std::fprintf(stderr, "sr: %s\n", err_sr.c_str());
    CHECK(ok_cw); if (!ok_cw) std::fprintf(stderr, "cw: %s\n", err_cw.c_str());
    CHECK(ok_cr); if (!ok_cr) std::fprintf(stderr, "cr: %s\n", err_cr.c_str());
    CHECK(recv_on_client.valid() && recv_on_server.valid());

    CHECK_OK(write_all(recv_on_client, "S2C_HANDLE_OK", 13));
    CHECK_OK(write_all(recv_on_server, "C2S_HANDLE_OK", 13));
    recv_on_client.reset();
    recv_on_server.reset();
    std::string t1, t2;
    CHECK(drain_to_string(tok_s1, t1) && t1 == "S2C_HANDLE_OK");
    CHECK(drain_to_string(tok_c1, t2) && t2 == "C2S_HANDLE_OK");

    // 2B: local_pair(a, b) 4 MiB each way + send_handle BOTH a->b and b->a (b is synchronous on Win32, so b alternates).
    Handle pa, pb, hx1, hx2, hy1, hy2;
    CHECK_OK(local_pair(pa, pb));
    CHECK_OK(local_pair(hx1, hx2));
    CHECK_OK(local_pair(hy1, hy2));
    constexpr int kRounds = 8;
    constexpr std::size_t kChunk = 512 * 1024;  // 8 * 512 KiB = 4 MiB each way
    Handle r_a, r_b;
    std::string ep_aw, ep_ar, ep_b;
    bool ok_aw = false, ok_ar = false, ok_bp = false;

    std::thread a_writer([&] {
        for (int r = 0; r < kRounds; ++r) {
            if (!write_chunked_pattern(pa, kChunk, 0x1111ULL, static_cast<std::size_t>(r) * kChunk, ep_aw)) return;
            if (r == 3) {
                Status sh = send_handle(pa, hx2.get());
                if (!sh.ok()) { ep_aw = sh.what; return; }
                hx2.reset();
            }
        }
        ok_aw = true;
    });
    std::thread a_reader([&] {
        for (int r = 0; r < kRounds; ++r) {
            if (!read_exact_checked(pa, kChunk, 0x2222ULL, static_cast<std::size_t>(r) * kChunk, ep_ar)) return;
            if (r == 3) {
                Status rh = recv_handle(pa, r_a);
                if (!rh.ok()) { ep_ar = rh.what; return; }
            }
        }
        ok_ar = true;
    });
    std::thread b_worker([&] {
        for (int r = 0; r < kRounds; ++r) {
            if (!write_chunked_pattern(pb, kChunk, 0x2222ULL, static_cast<std::size_t>(r) * kChunk, ep_b)) return;
            if (r == 3) {
                Status sh = send_handle(pb, hy2.get());
                if (!sh.ok()) { ep_b = sh.what; return; }
                hy2.reset();
            }
            if (!read_exact_checked(pb, kChunk, 0x1111ULL, static_cast<std::size_t>(r) * kChunk, ep_b)) return;
            if (r == 3) {
                Status rh = recv_handle(pb, r_b);
                if (!rh.ok()) { ep_b = rh.what; return; }
            }
        }
        ok_bp = true;
    });
    a_writer.join();
    a_reader.join();
    b_worker.join();
    CHECK(ok_aw); if (!ok_aw) std::fprintf(stderr, "a_w: %s\n", ep_aw.c_str());
    CHECK(ok_ar); if (!ok_ar) std::fprintf(stderr, "a_r: %s\n", ep_ar.c_str());
    CHECK(ok_bp); if (!ok_bp) std::fprintf(stderr, "b_w: %s\n", ep_b.c_str());
    CHECK_OK(write_all(r_a, "PAIR_B2A", 8)); r_a.reset();
    CHECK_OK(write_all(r_b, "PAIR_A2B", 8)); r_b.reset();
    CHECK(drain_to_string(hy1, t1) && t1 == "PAIR_B2A");
    CHECK(drain_to_string(hx1, t2) && t2 == "PAIR_A2B");

    // 2C: Cross-process Listener/connect_local client->server & server->client handle passing + simultaneous duplex.
    const std::string cep = endpoint("childipc");
    Listener clistener;
    CHECK_OK(Listener::listen(cep, clistener));
    Process child;
    SpawnOptions co;
    co.argv = {self, "torture", "ipc", cep};
    CHECK_OK(Process::spawn(co, child));
    Handle cconn;
    CHECK_OK(clistener.accept(cconn));
    Handle p_tok1, p_tok2, h_from_child;
    CHECK_OK(local_pair(p_tok1, p_tok2));
    constexpr std::size_t kCHalf = 256 * 1024;
    std::string e_cw, e_cr;
    bool c_wok = false, c_rok = false;
    std::thread p_w([&] {
        if (!write_chunked_pattern(cconn, kCHalf, 0x5E2FULL, 0, e_cw)) return;
        Status sh = send_handle(cconn, p_tok2.get());
        if (!sh.ok()) { e_cw = sh.what; return; }
        p_tok2.reset();
        if (!write_chunked_pattern(cconn, kCHalf, 0x5E2FULL, kCHalf, e_cw)) return;
        c_wok = true;
    });
    std::thread p_r([&] {
        if (!read_exact_checked(cconn, kCHalf, 0xC11EULL, 0, e_cr)) return;
        Status rh = recv_handle(cconn, h_from_child);
        if (!rh.ok()) { e_cr = rh.what; return; }
        if (!read_exact_checked(cconn, kCHalf, 0xC11EULL, kCHalf, e_cr)) return;
        c_rok = true;
    });
    p_w.join();
    p_r.join();
    CHECK(c_wok && c_rok);
    CHECK_OK(write_all(h_from_child, "FROM_PARENT_H", 13));
    h_from_child.reset();
    CHECK(drain_to_string(p_tok1, t1) && t1 == "FROM_CHILD_H");
    ExitStatus st;
    CHECK_OK(child.wait(st));
    CHECK(!st.signaled && st.code == 0);
}

// 3. Concurrent multi-thread Process::spawn verifying zero cross-child handle leakage + empty env block.
void torture_concurrent_spawn_no_handle_leak() {
    // Empty non-inherited environment block check (verifies Win32 double-NUL L"\0\0" safety).
    {
        Handle out_p, out_c;
        CHECK_OK(local_pair(out_p, out_c));
        SpawnOptions o;
        o.argv = {self, "torture", "env-empty"};
        o.inherit_environment = false;
        o.handles = {{1, out_c.get()}};
        Process p;
        CHECK_OK(Process::spawn(o, p));
        out_c.reset();
        std::string env_out;
        CHECK(drain_to_string(out_p, env_out));
        CHECK(env_out == "EMPTY_ENV\n");
        ExitStatus st;
        CHECK_OK(p.wait(st));
        CHECK(!st.signaled && st.code == 0);
    }

    // Read_pipe_deadline rapid flush-before-exit test (prevents PeekNamedPipe race loss on Win32).
    {
        Handle out_p, out_c;
        CHECK_OK(local_pair(out_p, out_c));
        SpawnOptions o;
        o.argv = {self, "torture", "pipe-tail"};
        o.handles = {{1, out_c.get()}};
        Process p;
        CHECK_OK(Process::spawn(o, p));
        out_c.reset();
        std::string tail;
        int code = -1;
        CHECK(lnk::read_pipe_deadline(out_p, p, lnk::system_clock(), 5000, 4096, tail, code).ok());
        CHECK(code == 0);
        CHECK(tail == "TAIL_PAYLOAD_LINE_1\nTAIL_PAYLOAD_LINE_2\n");
    }

    // 4 threads concurrently spawn sleepers + quick-exit children.
    // Every quick-exit child's write-pipe MUST hit EOF immediately BEFORE any sleeper exits;
    // any inherited-handle leak across concurrent spawns would pin the quick pipe open and hang!
    constexpr int kThreads = 4;
    constexpr int kRounds = 3;
    struct Sleeper {
        Process proc;
        Handle in_parent;
        Handle out_parent;
    };
    std::vector<std::vector<Sleeper>> sleepers(kThreads);
    std::atomic<int> failures{0};
    std::vector<std::thread> workers;

    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t] {
            for (int r = 0; r < kRounds; ++r) {
                Handle sin_p, sin_c, sout_p, sout_c;
                if (!local_pair(sin_p, sin_c).ok() || !local_pair(sout_p, sout_c).ok()) {
                    ++failures;
                    return;
                }
                SpawnOptions so;
                so.argv = {self, "torture", "leak-sleep"};
                so.handles = {{0, sin_c.get()}, {1, sout_c.get()}};
                Sleeper sl;
                if (!Process::spawn(so, sl.proc).ok()) {
                    ++failures;
                    return;
                }
                sin_c.reset();
                sout_c.reset();
                sl.in_parent = std::move(sin_p);
                sl.out_parent = std::move(sout_p);

                Handle qout_p, qout_c;
                if (!local_pair(qout_p, qout_c).ok()) {
                    ++failures;
                    sleepers[t].push_back(std::move(sl));
                    return;
                }
                const std::string tag = "T" + std::to_string(t) + "R" + std::to_string(r);
                SpawnOptions qo;
                qo.argv = {self, "torture", "leak-quick", tag};
                qo.handles = {{1, qout_c.get()}};
                Process qp;
                if (!Process::spawn(qo, qp).ok()) {
                    ++failures;
                    sleepers[t].push_back(std::move(sl));
                    return;
                }
                qout_c.reset();

                // Read quick child's stdout to EOF WHILE all sleepers across all threads are STILL alive!
                std::string qgot;
                if (!drain_to_string(qout_p, qgot) || qgot != tag + "\n") ++failures;
                ExitStatus qst;
                if (!qp.wait(qst).ok() || qst.signaled || qst.code != 0) ++failures;

                sleepers[t].push_back(std::move(sl));
            }
        });
    }
    for (auto& th : workers) th.join();
    CHECK(failures.load() == 0);

    // Now release all sleepers cleanly and verify zero leaked FDs on POSIX and clean exit everywhere.
    for (int t = 0; t < kThreads; ++t) {
        for (auto& sl : sleepers[t]) {
            sl.in_parent.reset();
            std::string sl_out;
            CHECK(drain_to_string(sl.out_parent, sl_out));
#if !defined(_WIN32)
            CHECK(sl_out == "0,1\n");
#endif
            ExitStatus st;
            CHECK_OK(sl.proc.wait(st));
            CHECK(!st.signaled && st.code == 0);
        }
    }
}

// 4. 16-process concurrent Lock + durable_replace + lock-free read_file contention hammer + UTF-8 paths.
void torture_16proc_lock_durable_and_utf8() {
    const std::string utf8_dir = "work/torture-\xcf\x80";
    CHECK_OK(durable_make_directory(utf8_dir));
    const std::string utf8_file = utf8_dir + "/caf\xc3\xa9.txt";
    CHECK_OK(durable_replace(utf8_file, "utf8-ok", 7));
    std::string uout;
    CHECK_OK(read_file(utf8_file, 1024, uout));
    CHECK(uout == "utf8-ok");

    const std::string work_abs = fs::absolute("work").string();
    const std::string data_path = work_abs + "/hammer.dat";
    const std::string lock_path = work_abs + "/hammer.lock";
    const std::string init = "gen=0;pid=0;sum=0;";
    CHECK_OK(durable_replace(data_path, init.data(), init.size()));

    constexpr int kWorkers = 16;
    constexpr int kUpdatesPerWorker = 10;
    std::vector<Process> workers(kWorkers);
    std::vector<Process> readers(2);

    for (int r = 0; r < 2; ++r) {
        SpawnOptions ro;
        ro.argv = {self, "torture", "hammer-reader", data_path, "120"};
        CHECK_OK(Process::spawn(ro, readers[r]));
    }
    for (int w = 0; w < kWorkers; ++w) {
        SpawnOptions wo;
        wo.argv = {self, "torture", "hammer", work_abs, std::to_string(w), std::to_string(kUpdatesPerWorker)};
        CHECK_OK(Process::spawn(wo, workers[w]));
    }

    // Parent also acts as lock-free reader while 16 processes contend.
    for (int i = 0; i < 60; ++i) {
        std::string snap;
        CHECK_OK(read_file(data_path, 4096, snap));
        unsigned long long gen = 0, pid = 0, sum = 0;
        CHECK(std::sscanf(snap.c_str(), "gen=%llu;pid=%llu;sum=%llu;", &gen, &pid, &sum) == 3);
        CHECK(sum == gen * 1315423911ULL + pid * 2654435761ULL);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    for (int w = 0; w < kWorkers; ++w) {
        ExitStatus st;
        CHECK_OK(workers[w].wait(st));
        CHECK(!st.signaled && st.code == 0);
    }
    for (int r = 0; r < 2; ++r) {
        ExitStatus st;
        CHECK_OK(readers[r].wait(st));
        CHECK(!st.signaled && st.code == 0);
    }

    std::string final_data;
    CHECK_OK(read_file(data_path, 4096, final_data));
    unsigned long long gen = 0, pid = 0, sum = 0;
    CHECK(std::sscanf(final_data.c_str(), "gen=%llu;pid=%llu;sum=%llu;", &gen, &pid, &sum) == 3);
    CHECK(gen == static_cast<unsigned long long>(kWorkers * kUpdatesPerWorker));
    CHECK(sum == gen * 1315423911ULL + pid * 2654435761ULL);
    CHECK(!fs::exists(data_path + ".tmp"));

    Lock post_lock;
    CHECK_OK(Lock::try_acquire(lock_path, post_lock));
}


// 5. [C-02] Resistance against rogue peer forging raw handle integers to close receiver handles.
void torture_c02_handle_spoof_resistance() {
    Lock boot_lock;
    CHECK_OK(Lock::try_acquire("work/c02_boot.lock", boot_lock));

    Handle held_in_p, held_in_c;
    CHECK_OK(local_pair(held_in_p, held_in_c));
    Process held_child;
    SpawnOptions hopt;
    hopt.argv = {self, "torture", "leak-sleep"};
    hopt.handles = {{0, held_in_c.get()}};
    CHECK_OK(Process::spawn(hopt, held_child));
    held_in_c.reset();

    Handle guard1_a, guard1_b, guard2_a, guard2_b;
    CHECK_OK(local_pair(guard1_a, guard1_b));
    CHECK_OK(local_pair(guard2_a, guard2_b));

    // 5A: Intra-process raw handle byte injection must fail Code::invalid and leave guard1_a untouched.
    {
        Handle pa, pb, forged;
        CHECK_OK(local_pair(pa, pb));
        unsigned char raw[9];
        raw[0] = 'H';
        std::uint64_t val = static_cast<std::uint64_t>(guard1_a.get());
        std::memcpy(raw + 1, &val, sizeof(val));
        CHECK_OK(write_all(pa, raw, sizeof(raw)));
        CHECK_REFUSED(recv_handle(pb, forged), Code::invalid);
        CHECK(!forged.valid());
    }

    // 5B: Cross-process rogue child bypasses send_handle and sends Core's protected handle integers + pseudo-handles.
    const std::string ep = endpoint("c02rogue");
    Listener listener;
    CHECK_OK(Listener::listen(ep, listener));
    Handle rin_p, rin_c;
    CHECK_OK(local_pair(rin_p, rin_c));
    Process rogue;
    SpawnOptions ropt;
    ropt.argv = {self,
                 "torture",
                 "c02-rogue",
                 ep,
                 std::to_string(static_cast<long long>(guard1_a.get())),
                 std::to_string(static_cast<long long>(guard2_a.get()))};
    ropt.handles = {{0, rin_c.get()}};
    CHECK_OK(Process::spawn(ropt, rogue));
    rin_c.reset();

    Handle rconn;
    CHECK_OK(listener.accept(rconn));

    for (int i = 0; i < 3; ++i) {
        Handle forged;
        Status rs = recv_handle(rconn, forged);
        if (rs.ok()) {
            // Even if rogue had an object at that numeric slot on Windows, pull-model minted a fresh handle slot.
            CHECK(forged.valid());
            CHECK(forged.get() != guard1_a.get() && forged.get() != guard2_a.get());
        } else {
            CHECK(rs.code == Code::invalid);
            CHECK(!forged.valid());
        }
        // ~Handle() runs here on every iteration: Core's own kernel objects MUST remain untouched!
    }
    // Pseudo-handle (-1) and null (0) MUST always refuse with Code::invalid.
    Handle pseudo_h, null_h;
    CHECK_REFUSED(recv_handle(rconn, pseudo_h), Code::invalid);
    CHECK(!pseudo_h.valid());
    CHECK_REFUSED(recv_handle(rconn, null_h), Code::invalid);
    CHECK(!null_h.valid());

    // Prove Core's own guard pipes, boot lock, and held child JobObject/process are 100% open and functional!
    CHECK_OK(write_all(guard1_a, "GUARD1_LIVE", 11));
    CHECK_OK(write_all(guard2_a, "GUARD2_LIVE", 11));
    guard1_a.reset();
    guard2_a.reset();
    std::string g1, g2;
    CHECK(drain_to_string(guard1_b, g1) && g1 == "GUARD1_LIVE");
    CHECK(drain_to_string(guard2_b, g2) && g2 == "GUARD2_LIVE");

    Lock rival;
    CHECK_REFUSED(Lock::try_acquire("work/c02_boot.lock", rival), Code::busy);
    bool held_ended = true;
    ExitStatus held_st;
    CHECK_OK(held_child.poll(held_ended, held_st));
    CHECK(!held_ended);

    rin_p.reset();
    held_in_p.reset();
    ExitStatus rst, hst;
    CHECK_OK(rogue.wait(rst));
    CHECK(!rst.signaled && rst.code == 0);
    CHECK_OK(held_child.wait(hst));
    CHECK(!hst.signaled && hst.code == 0);
}

}  // namespace

int main(int argc, char** argv) {
    int child = run_child_mode(argc, argv);
    if (child >= 0) return child;
    CHECK_OK(self_path(self));
    fs::remove_all("work");
    fs::create_directories("work");

    phase("torture_udp_connreset_and_drain");
    torture_udp_connreset_and_drain();
    phase("torture_full_duplex_and_handles");
    torture_full_duplex_and_handles();
    phase("torture_concurrent_spawn_no_handle_leak");
    torture_concurrent_spawn_no_handle_leak();
    phase("torture_16proc_lock_durable_and_utf8");
    torture_16proc_lock_durable_and_utf8();
    phase("torture_c02_handle_spoof_resistance");
    torture_c02_handle_spoof_resistance();
    phase("torture_send_handle_unconsumed_disconnect_no_leak");
    {
        auto current_handle_count = []() -> std::uint64_t {
#if defined(_WIN32)
            DWORD cnt = 0;
            return GetProcessHandleCount(GetCurrentProcess(), &cnt) ? static_cast<std::uint64_t>(cnt) : 0ULL;
#else
            std::uint64_t cnt = 0;
            for (int fd = 0; fd < 1024; ++fd) cnt += (::fcntl(fd, F_GETFD) >= 0) ? 1ULL : 0ULL;
            return cnt;
#endif
        };

        // Warm up any one-time Win32 named-pipe / security descriptor allocations, then snapshot baseline.
        {
            Handle wa, wb, wp1, wp2;
            CHECK_OK(local_pair(wa, wb));
            CHECK_OK(local_pair(wp1, wp2));
            CHECK_OK(send_handle(wa, wp2.get()));
            wp2.reset();
            wb.reset();
            wa.reset();
            std::string tmp;
            CHECK(drain_to_string(wp1, tmp) && tmp.empty());
        }
        const std::uint64_t base_handles = current_handle_count();

        // 6A: 200x intra-process send_handle -> receiver drops without recv_handle -> sender closes channel.
        for (int i = 0; i < 200; ++i) {
            Handle ch_a, ch_b, pay_a, pay_b;
            CHECK_OK(local_pair(ch_a, ch_b));
            CHECK_OK(local_pair(pay_a, pay_b));
            CHECK_OK(send_handle(ch_a, pay_b.get()));
            pay_b.reset();
            ch_b.reset();  // receiver disconnects before recv_handle
            ch_a.reset();  // sender closes channel: must close staged handle with zero leaks
            char c = 0;
            std::size_t got = 1;
            CHECK_OK(read_some(pay_a, &c, 1, got));
            CHECK(got == 0);
        }
        const std::uint64_t after_intra = current_handle_count();
        CHECK(after_intra <= base_handles + 4);

        // 6B: Disconnect observed while sender channel stays open (write_all returns Code::closed).
        for (int i = 0; i < 32; ++i) {
            Handle ch_a, ch_b, pay_a, pay_b;
            CHECK_OK(local_pair(ch_a, ch_b));
            CHECK_OK(local_pair(pay_a, pay_b));
            CHECK_OK(send_handle(ch_a, pay_b.get()));
            pay_b.reset();
            ch_b.reset();
            CHECK_REFUSED(write_all(ch_a, "x", 1), Code::closed);
#if defined(_WIN32)
            // On Win32, disconnect on ch_a already dropped staged handles even before ch_a.reset().
            char c = 0;
            std::size_t got = 1;
            CHECK_OK(read_some(pay_a, &c, 1, got));
            CHECK(got == 0);
#endif
            ch_a.reset();
            char c2 = 0;
            std::size_t got2 = 1;
            CHECK_OK(read_some(pay_a, &c2, 1, got2));
            CHECK(got2 == 0);
        }
        CHECK(current_handle_count() <= base_handles + 4);

        // 6C: 16x cross-process send_handle -> child disconnects without recv_handle -> parent closes channel.
        const std::string ep = endpoint("drop_no_recv");
        Listener listener;
        CHECK_OK(Listener::listen(ep, listener));
        for (int i = 0; i < 16; ++i) {
            Handle in_p, in_c, conn, pay_a, pay_b;
            CHECK_OK(local_pair(in_p, in_c));
            Process child_p;
            SpawnOptions co;
            co.argv = {self, "torture", "drop-without-recv", ep};
            co.handles = {{0, in_c.get()}};
            CHECK_OK(Process::spawn(co, child_p));
            in_c.reset();
            CHECK_OK(listener.accept(conn));
            CHECK_OK(local_pair(pay_a, pay_b));
            CHECK_OK(send_handle(conn, pay_b.get()));
            pay_b.reset();
            in_p.reset();  // release child to close conn without recv_handle and exit
            ExitStatus st;
            CHECK_OK(child_p.wait(st));
            CHECK(!st.signaled && st.code == 0);
            conn.reset();  // closes staged cross-process duplicate + ack event
            char c = 0;
            std::size_t got = 1;
            CHECK_OK(read_some(pay_a, &c, 1, got));
            CHECK(got == 0);
        }
        listener.close();
        CHECK(current_handle_count() <= base_handles + 4);
    }

    fs::remove_all("work");
    return check::finish("core_platform_torture_test");
}
