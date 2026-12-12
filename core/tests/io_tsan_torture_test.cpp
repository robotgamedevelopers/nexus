// Kernel Squad 8 Torture: 1-byte short-I/O, EINTR storm, SCM_RIGHTS / MSG_CTRUNC FD leak,
// integer/signed-overflow bounds, and 16-thread TSan/ASan/UBSan concurrency hammer across Core L1..L7.
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "boot/boot.h"
#include "check.h"
#include "children.h"
#include "crypto/crypto.h"
#include "held/held.h"
#include "interface/interface.h"
#include "link/link.h"
#include "platform/platform.h"
#include "record/record.h"
#include "supervisor/supervisor.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace nexus::core;
namespace fs = std::filesystem;
namespace iface = nexus::core::interface;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

#if !defined(_WIN32)
int open_fds() {
    int count = 0;
    for (int fd = 0; fd < 2048; ++fd) {
        if (::fcntl(fd, F_GETFD) >= 0) ++count;
    }
    return count;
}

std::atomic<int> g_sigusr1_hits{0};
void sigusr1_handler(int) {
    g_sigusr1_hits.fetch_add(1, std::memory_order_relaxed);
}

struct Sigusr1Guard {
    struct sigaction old_sa {};
    bool installed = false;
    Sigusr1Guard() {
        struct sigaction sa {};
        sa.sa_handler = sigusr1_handler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;  // Explicitly NO SA_RESTART -> triggers EINTR on blocking syscalls!
        installed = (::sigaction(SIGUSR1, &sa, &old_sa) == 0);
    }
    ~Sigusr1Guard() {
        if (installed) ::sigaction(SIGUSR1, &old_sa, nullptr);
    }
};

// Sends exact bytes dripped 1 byte at a time via POSIX send/write.
bool drip_one_byte_at_a_time(const platform::Handle& conn, const void* data, std::size_t size) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    int fd = static_cast<int>(conn.get());
    for (std::size_t i = 0; i < size; ++i) {
        for (;;) {
            ssize_t n = ::send(fd, p + i, 1, 0);
            if (n < 0 && errno == EINTR) continue;
            if (n == 1) break;
            return false;
        }
        if ((i & 255u) == 255u) std::this_thread::yield();
    }
    return true;
}

bool send_scm_rights(const platform::Handle& conn, const void* bytes, std::size_t len, const std::vector<int>& fds) {
    iovec io{const_cast<void*>(bytes), len};
    const std::size_t cmsg_payload = fds.size() * sizeof(int);
    std::vector<char> ctrl(CMSG_SPACE(cmsg_payload), 0);
    msghdr msg{};
    msg.msg_iov = &io;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl.data();
    msg.msg_controllen = static_cast<decltype(msg.msg_controllen)>(ctrl.size());
    cmsghdr* h = CMSG_FIRSTHDR(&msg);
    h->cmsg_level = SOL_SOCKET;
    h->cmsg_type = SCM_RIGHTS;
    h->cmsg_len = static_cast<decltype(h->cmsg_len)>(CMSG_LEN(cmsg_payload));
    std::memcpy(CMSG_DATA(h), fds.data(), cmsg_payload);
    for (;;) {
        ssize_t n = ::sendmsg(static_cast<int>(conn.get()), &msg, 0);
        if (n >= 0) return static_cast<std::size_t>(n) == len;
        if (errno != EINTR) return false;
    }
}

void torture_one_byte_drip_and_eintr_storm() {
    phase("1_one_byte_drip_and_eintr_storm");
    Sigusr1Guard sig_guard;
    const int fds_before = open_fds();

    {
        platform::Handle cs, as;
        CHECK_OK(platform::local_pair(cs, as));
        iface::Session core_s(iface::Role::core), srv(iface::Role::application);

        std::thread client_t([&] {
            (void)srv.client_handshake(as, iface::Hello{iface::Side::window, 1, 0, 0, iface::schema_build(), 1, 1});
        });
        iface::Hello hello;
        CHECK_OK(core_s.accept_hello(cs, hello));
        client_t.join();

        // Prepare a 64 KiB Handover + a Surface frame with attached Handle + a ProcessNotice(lent) with Handle.
        iface::Message ho;
        ho.kind = iface::MessageKind::handover;
        ho.handover.side = iface::Side::window;
        ho.handover.generation = 42;
        ho.handover.payload.resize(65536);
        for (std::size_t i = 0; i < ho.handover.payload.size(); ++i) ho.handover.payload[i] = static_cast<std::uint8_t>(i * 17 + 3);

        std::vector<std::uint8_t> ho_body;
        CHECK_OK(iface::encode_message(ho, iface::kMaxFrameBytes, ho_body));

        platform::Handle pa, pb;
        CHECK_OK(platform::local_pair(pa, pb));
        CHECK_OK(platform::write_all(pb, "SURFX", 5));

        iface::Message sf;
        sf.kind = iface::MessageKind::surface;
        sf.surface = {99, 1920, 1080, 2.0f, iface::SurfaceKind::shm, 7680, 1};
        std::vector<std::uint8_t> sf_body;
        CHECK_OK(iface::encode_message(sf, iface::kMaxFrameBytes, sf_body));

        std::atomic<bool> stop_storm{false};
        std::atomic<bool> drip_ok{true};
        pthread_t reader_tid = pthread_self();

        std::thread storm_t([&] {
            while (!stop_storm.load(std::memory_order_relaxed)) {
                ::pthread_kill(reader_tid, SIGUSR1);
                std::this_thread::sleep_for(std::chrono::microseconds(150));
            }
        });

        std::thread writer_t([&] {
            std::uint8_t hdr1[8] = {'N', 'I', 0, 0, 0, 0, 0, 0};
            std::uint32_t l1 = static_cast<std::uint32_t>(ho_body.size());
            hdr1[4] = static_cast<std::uint8_t>(l1 & 0xFFu);
            hdr1[5] = static_cast<std::uint8_t>((l1 >> 8) & 0xFFu);
            hdr1[6] = static_cast<std::uint8_t>((l1 >> 16) & 0xFFu);
            hdr1[7] = static_cast<std::uint8_t>((l1 >> 24) & 0xFFu);
            if (!drip_one_byte_at_a_time(as, hdr1, 8) || !drip_one_byte_at_a_time(as, ho_body.data(), ho_body.size())) {
                drip_ok.store(false);
                return;
            }
            // Wait slightly mid-header on frame 2 to exercise partial header splitting.
            std::uint8_t hdr2[8] = {'N', 'I', 1, 0, 0, 0, 0, 0};
            std::uint32_t l2 = static_cast<std::uint32_t>(sf_body.size());
            hdr2[4] = static_cast<std::uint8_t>(l2 & 0xFFu);
            hdr2[5] = static_cast<std::uint8_t>((l2 >> 8) & 0xFFu);
            hdr2[6] = static_cast<std::uint8_t>((l2 >> 16) & 0xFFu);
            hdr2[7] = static_cast<std::uint8_t>((l2 >> 24) & 0xFFu);
            if (!drip_one_byte_at_a_time(as, hdr2, 3)) { drip_ok.store(false); return; }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            if (!drip_one_byte_at_a_time(as, hdr2 + 3, 5) || !drip_one_byte_at_a_time(as, sf_body.data(), sf_body.size())) {
                drip_ok.store(false);
                return;
            }
            if (!platform::send_handle(as, pa.get()).ok()) {
                drip_ok.store(false);
            }
        });

        iface::Message m1, m2;
        CHECK_OK(core_s.recv(cs, m1));
        CHECK_OK(core_s.recv(cs, m2));
        stop_storm.store(true);
        writer_t.join();
        storm_t.join();

        CHECK(drip_ok.load());
        CHECK(m1.kind == iface::MessageKind::handover && m1.handover.payload == ho.handover.payload);
        CHECK(m2.kind == iface::MessageKind::surface && m2.surface.frame_number == 99 && m2.handle.valid());
        if (m2.handle.valid()) {
            char buf[6] = {};
            std::size_t got = 0;
            std::size_t total = 0;
            while (total < 5) {
                CHECK_OK(platform::read_some(m2.handle, buf + total, 5 - total, got));
                if (got == 0) break;
                total += got;
            }
            CHECK(total == 5 && std::memcmp(buf, "SURFX", 5) == 0);
        }
    }
    CHECK(open_fds() == fds_before);
}

void torture_scm_rights_msg_ctrunc_and_unexpected() {
    phase("2_scm_rights_msg_ctrunc_and_unexpected");
    const int fds_before = open_fds();

    {
        // Retain all 20 donors until the three independent receive cases finish.
        std::vector<platform::Handle> donor;
        std::vector<int> raw_fds;
        for (int i = 0; i < 10; ++i) {
            platform::Handle p, q;
            CHECK_OK(platform::local_pair(p, q));
            raw_fds.push_back(static_cast<int>(p.get()));
            raw_fds.push_back(static_cast<int>(q.get()));
            donor.push_back(std::move(p));
            donor.push_back(std::move(q));
        }

        {
            platform::Handle a, b;
            CHECK_OK(platform::local_pair(a, b));
            // Require the descriptor-count refusal on every round of the same stream.
            for (int r = 0; r < 5; ++r) {
                char hbyte = 'H';
                const bool sent = send_scm_rights(a, &hbyte, 1, raw_fds);
                CHECK(sent);
                if (!sent) break;
                platform::Handle got_h;
                CHECK_REFUSED(platform::recv_handle(b, got_h), platform::Code::invalid);
                CHECK(!got_h.valid());
            }
        }
        {
            platform::Handle a, b;
            CHECK_OK(platform::local_pair(a, b));
            std::vector<int> max_fds(253, raw_fds[0]);
            char hbyte = 'H';
            const bool sent = send_scm_rights(a, &hbyte, 1, max_fds);
            CHECK(sent);
            if (sent) {
                platform::Handle got_h;
                const auto status = platform::recv_handle(b, got_h);
                auto expected = platform::Code::invalid;
#if defined(__APPLE__)
                // Darwin can refuse this large batch in recvmsg before the descriptor count
                // reaches recv_handle. The stream need not be at the next message boundary.
                if (status.code == platform::Code::os && status.os_error == EMSGSIZE) {
                    expected = platform::Code::os;
                }
#endif
                CHECK_REFUSED(status, expected);
                CHECK(!got_h.valid());
            }
        }
        {
            // Use a fresh stream so a previous OS refusal cannot affect the plain read.
            platform::Handle a, b;
            CHECK_OK(platform::local_pair(a, b));
            std::vector<int> four(raw_fds.begin(), raw_fds.begin() + 4);
            const char plain[] = "STUFFED!";
            const bool sent = send_scm_rights(a, plain, 8, four);
            CHECK(sent);
            if (sent) {
                char buf[16] = {};
                std::size_t got = 0;
                CHECK_REFUSED(platform::read_some(b, buf, sizeof buf, got), platform::Code::invalid);
                CHECK(got == 0);
            }
        }
    }
    CHECK(open_fds() == fds_before);

    // Also test Session::recv refusing unexpected SCM_RIGHTS stuffed onto header/body!
    {
        platform::Handle cs, as;
        CHECK_OK(platform::local_pair(cs, as));
        iface::Session core_s(iface::Role::core), srv(iface::Role::application);
        std::thread ct([&] {
            (void)srv.client_handshake(as, iface::Hello{iface::Side::server, 1, 0, 0, iface::schema_build(), 1, 1});
        });
        iface::Hello hello;
        CHECK_OK(core_s.accept_hello(cs, hello));
        ct.join();

        platform::Handle p, q;
        CHECK_OK(platform::local_pair(p, q));
        iface::Message hb;
        hb.kind = iface::MessageKind::heartbeat;
        hb.heartbeat = {iface::Side::server, 1};
        std::vector<std::uint8_t> body;
        CHECK_OK(iface::encode_message(hb, iface::kMaxFrameBytes, body));
        std::uint8_t hdr[8] = {'N', 'I', 0, 0, 0, 0, 0, 0};
        std::uint32_t blen = static_cast<std::uint32_t>(body.size());
        hdr[4] = static_cast<std::uint8_t>(blen & 0xFFu);
        hdr[5] = static_cast<std::uint8_t>((blen >> 8) & 0xFFu);
        hdr[6] = static_cast<std::uint8_t>((blen >> 16) & 0xFFu);
        hdr[7] = static_cast<std::uint8_t>((blen >> 24) & 0xFFu);

        CHECK(send_scm_rights(as, hdr, 8, {static_cast<int>(p.get())}));
        CHECK_OK(platform::write_all(as, body.data(), body.size()));
        p.reset();
        q.reset();

        iface::Message recv_msg;
        platform::Status s = core_s.recv(cs, recv_msg);
        CHECK(!s.ok());
        CHECK(core_s.phase() == iface::Phase::refused);
    }
    CHECK(open_fds() == fds_before);
}
#endif

class ExtremeClock final : public boot::Clock {
public:
    explicit ExtremeClock(std::int64_t t) : now_(t) {}
    std::int64_t now_ms() override { return now_; }
    void sleep_ms(int) override { now_ = std::numeric_limits<std::int64_t>::max(); }
    void set(std::int64_t t) { now_ = t; }

private:
    std::int64_t now_;
};

class LinkExtremeClock final : public link::Clock {
public:
    explicit LinkExtremeClock(std::int64_t t) : now_(t) {}
    std::int64_t now_ms() override { return now_; }
    void set(std::int64_t t) { now_ = t; }

private:
    std::int64_t now_;
};

class NullTransport final : public link::DatagramTransport {
public:
    link::Status send(const link::Endpoint&, const std::uint8_t*, std::size_t) override { return {}; }
    link::Status receive(link::Endpoint&, std::vector<std::uint8_t>&, bool& got) override { got = false; return {}; }
};

void torture_integer_overflow_and_bounds(const std::string& self_exe) {
    phase("3_integer_overflow_and_bounds");
    fs::create_directories("work/int_boot");
    // 1. boot::launch deadline_ms signed overflow near INT64_MAX
    {
        std::string app_id;
        CHECK_OK(boot::install("work/int_boot", self_exe, app_id));
        ExtremeClock clk(std::numeric_limits<std::int64_t>::max() - 10);
        boot::LaunchOptions lopts;
        lopts.poll_ms = 5;
        lopts.deadline_ms = 500;
        platform::ExitStatus est;
        // Wait: child is real self running `run` -> exits quickly; at minimum deadline_ms addition must not UBSan-trap!
        (void)boot::launch("work/int_boot", clk, lopts, est);
    }

    // 2. link::slice_fragments overflow on max_frag_payload = SIZE_MAX
    {
        std::vector<std::uint8_t> payload = {1, 2, 3};
        std::vector<std::vector<std::uint8_t>> frames;
        link::Status ls = link::slice_fragments(7, 1, 0, payload, std::numeric_limits<std::size_t>::max(), frames);
        CHECK(ls.ok() && frames.size() == 1);
    }

    // 3. link::Session::write_channel size_t wraparound + link RTO/next_tx signed overflow
    {
        std::vector<std::uint8_t> key(32, 0xA5);
        link::Aes256OcbCipher c;
        CHECK(link::Aes256OcbCipher::create(key, c).ok());
        NullTransport tr;
        LinkExtremeClock lclk(std::numeric_limits<std::int64_t>::max() - 10);
        link::SessionOptions opts;
        link::MemoryEpochStore opts_epochs;
        opts.epochs = &opts_epochs;
        opts.role = link::Role::client;
        opts.peer = {"127.0.0.1", 5000};
        opts.tx_queue_limit = 4096;
        opts.initial_rto_ms = std::numeric_limits<std::int64_t>::max() / 2 + 100;
        opts.max_rto_ms = std::numeric_limits<std::int64_t>::max();
        opts.heartbeat_ms = 5000;
        link::Session sess(opts, c, tr, lclk);
        link::ChannelId ch = 0;
        CHECK(sess.open_channel("data", ch).ok());
        std::uint8_t dummy[16] = {};
        CHECK(sess.write_channel(ch, dummy, 16).ok());
        // Must reject cleanly instead of wrapping ch.tx_buf.size() + size around SIZE_MAX!
        link::Status ws = sess.write_channel(ch, dummy, std::numeric_limits<std::size_t>::max() - 4);
        CHECK(!ws.ok());
        // Tick & transmit near INT64_MAX must not UBSan-overflow next_tx_ms_ or rto_ms_ * 2!
        CHECK(sess.tick().ok());
        lclk.set(std::numeric_limits<std::int64_t>::max());
        CHECK(sess.tick().ok());
    }

    // 4. link::Session::apply_diff chunk offset wraparound near UINT64_MAX
    {
        link::WireDiff diff;
        diff.opens.push_back({1, "c"});
        diff.chunks.push_back({1, std::numeric_limits<std::uint64_t>::max() - 2, {1, 2, 3, 4, 5}});
        std::vector<std::uint8_t> diff_bytes;
        CHECK(link::encode_diff(diff, diff_bytes).ok());
        std::vector<std::uint8_t> key(32, 0x5A);
        link::Aes256OcbCipher c1, c2;
        CHECK(link::Aes256OcbCipher::create(key, c1).ok());
        CHECK(link::Aes256OcbCipher::create(key, c2).ok());
        link::WireInstruction inst{link::kProtocolVersion, 0, 1, 0, 0, diff_bytes, {}};
        std::vector<std::uint8_t> inst_bytes, frame, pkt;
        CHECK(link::encode_instruction(inst, inst_bytes).ok());
        std::vector<std::vector<std::uint8_t>> frames;
        CHECK(link::slice_fragments(1, 10, 0, inst_bytes, 1200, frames).ok());
        // epoch 1, counter 1 (link.h's layout): a packet of epoch 0 is at a fresh session's floor and never taken in
        CHECK(c1.seal((std::uint64_t{1} << 63) | (std::uint64_t{1} << link::kCounterBits) | 1ULL, frames[0].data(), frames[0].size(), pkt).ok());

        struct OnePktTransport final : public link::DatagramTransport {
            std::vector<std::uint8_t> p;
            bool sent = false;
            link::Status send(const link::Endpoint&, const std::uint8_t*, std::size_t) override { return {}; }
            link::Status receive(link::Endpoint& from, std::vector<std::uint8_t>& out, bool& got) override {
                if (sent) { got = false; return {}; }
                sent = true;
                from = {"127.0.0.1", 5000};
                out = p;
                got = true;
                return {};
            }
        } tr;
        tr.p = std::move(pkt);
        LinkExtremeClock lclk(100);
        link::SessionOptions opts;
        link::MemoryEpochStore opts_epochs;
        opts.epochs = &opts_epochs;
        opts.role = link::Role::client;
        opts.peer = {"127.0.0.1", 5000};
        link::Session sess(opts, c2, tr, lclk);
        CHECK(sess.tick().ok());
        std::size_t got = 0;
        std::uint8_t buf[16] = {};
        CHECK(sess.read_channel(1, buf, sizeof buf, got).ok() && got == 0);
    }

    // 5. Supervisor probation_deadline_ms_ / crash_loop_window_ms signed overflow near INT64_MAX/INT64_MIN
    {
        struct MemStore final : public supervisor::RecordStore {
            supervisor::SupervisorRecord r;
            platform::Status load(supervisor::SupervisorRecord& out) override { out = r; return {}; }
            platform::Status save(const supervisor::SupervisorRecord& rec) override { r = rec; return {}; }
            bool build_placed(const std::string& root, const std::string& b) const override { return supervisor::FileRecordStore(root).is_placed(b); }
            platform::Status read_build_manifest_info(const std::string& root, const std::string& b, supervisor::ManifestInfo& o) const override { return supervisor::FileRecordStore(root).read_manifest_info(b, o); }
            platform::Status verify_build_placed(const std::string&, const std::string&, supervisor::PackageVerifier&) const override { return {}; }
        } store;
        struct NoopHeld final : public supervisor::HeldHost {
            platform::Status lend_to(supervisor::PairId) override { return {}; }
            platform::Status activate(supervisor::PairId) override { return {}; }
            void revoke(supervisor::PairId) override {}
            std::vector<std::string> list_held() const override { return {}; }
        } held;
        struct FakePeer final : public supervisor::AppPeer {
            std::vector<supervisor::AppEvent> evs;
            platform::Status start_pair(supervisor::PairId pid, const std::string&, const std::string&,
                                        const std::vector<std::uint8_t>&) override {
                auto mk = [&](supervisor::AppRole r, supervisor::AppEvent::Kind k, supervisor::SchemaVersion v = {},
                              std::uint64_t sh = 0, std::uint64_t fn = 0) {
                    supervisor::AppEvent e;
                    e.pair = pid; e.role = r; e.kind = k; e.version = v; e.surface_handle = sh; e.frame_number = fn;
                    return e;
                };
                evs.push_back(mk(supervisor::AppRole::server, supervisor::AppEvent::Kind::hello, {1, 0}));
                evs.push_back(mk(supervisor::AppRole::window, supervisor::AppEvent::Kind::hello, {1, 0}));
                evs.push_back(mk(supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_passed));
                evs.push_back(mk(supervisor::AppRole::server, supervisor::AppEvent::Kind::ready));
                evs.push_back(mk(supervisor::AppRole::window, supervisor::AppEvent::Kind::ready));
                evs.push_back(mk(supervisor::AppRole::window, supervisor::AppEvent::Kind::surface_frame, {}, 77, 1));
                return {};
            }
            platform::Status stop_pair(supervisor::PairId) override { return {}; }
            platform::Status request_handover(supervisor::PairId, std::vector<std::uint8_t>&) override { return {}; }
            void send_frame_tick(supervisor::PairId, std::uint64_t) override {}
            void switch_presentation(supervisor::PairId, std::uint64_t, std::uint64_t) override {}
            void set_idle(supervisor::PairId, bool) override {}
            void poll_events(std::vector<supervisor::AppEvent>& out) override { out.swap(evs); }
        } peer;

        struct AcceptVerifier final : public supervisor::PackageVerifier {
            platform::Status verify(const std::string&, const supervisor::AppPackage&) override { return {}; }
        } accept_v;
        fs::create_directories("work/int_sup/apps/0123456789abcdef");
        const std::string adir = "work/int_sup/apps/0123456789abcdef";
        const char* placed_str = "0123456789abcdef\n";
        CHECK_OK(platform::durable_replace(adir + "/placed", placed_str, std::strlen(placed_str)));
        CHECK_OK(platform::durable_replace(adir + "/server", "s", 1));
        CHECK_OK(platform::durable_replace(adir + "/window", "w", 1));
        const char* man = "NXAPP1\nhash 0123456789abcdef\nschema 1 0 0\nstate_epoch 1 1\nsignature -\n";
        CHECK_OK(platform::durable_replace(adir + "/manifest", man, std::strlen(man)));

        ExtremeClock sclk(std::numeric_limits<std::int64_t>::max() - 10);
        supervisor::Options sopts;
        sopts.probation_ms = 5000;
        sopts.check_timeout_ms = 5000;
        sopts.heartbeat_timeout_ms = 5000;
        supervisor::Supervisor sup("work/int_sup", store, held, peer, sclk, sopts, accept_v);
        CHECK_OK(sup.start());
        CHECK_OK(sup.swap("0123456789abcdef"));
        CHECK_OK(sup.step());
        sup.on_frame_tick();  // Triggers probation_deadline_ms_ = now + probation_ms!
        CHECK_OK(sup.step());
        // Crash loop near INT64_MIN
        ExtremeClock min_clk(std::numeric_limits<std::int64_t>::min() + 10);
        supervisor::Options sopts2;
        sopts2.crash_loop_window_ms = 5000;
        supervisor::Supervisor sup2("work/int_sup", store, held, peer, min_clk, sopts2, accept_v);
        CHECK_OK(sup2.start());
        CHECK_OK(sup2.enter_rescue("done"));
    }

    // 6. posix read_file with SIZE_MAX limit must not wrap bytes.size() + n
    {
        CHECK_OK(platform::durable_replace("work/int_max_read.txt", "hello", 5));
        std::string out;
        CHECK_OK(platform::read_file("work/int_max_read.txt", std::numeric_limits<std::size_t>::max(), out));
        CHECK(out == "hello");
    }
}

void torture_multithreaded_tsan_hammer(const std::string& self_exe) {
    phase("4_multithreaded_tsan_hammer");
    fs::create_directories("work/mt_lock");
    fs::create_directories("work/mt_rec");

    // Seed shared CoreRecord cleanly
    record::CoreRecord seed;
    seed.last_good = {"1000000000000001", "/app", 1, 0, 1, 1};
    CHECK_OK(record::save("work/mt_rec", seed));

    // Shared read-only AesOcb key context across 16 threads
    const std::uint8_t ocb_key[32] = {1, 2, 3, 4, 5};
    crypto::AesOcb shared_ocb;
    CHECK(shared_ocb.init(ocb_key, sizeof ocb_key).ok());

    constexpr int kThreads = 16;
    std::vector<int> errs(kThreads, 0);
    std::vector<std::thread> workers;
    workers.reserve(kThreads);

    for (int tid = 0; tid < kThreads; ++tid) {
        workers.emplace_back([&, tid] {
            int fail = 0;
            // A. Shared Lock contention + per-thread durable_replace/read_file
            for (int iter = 0; iter < 12; ++iter) {
                platform::Lock lk;
                platform::Status ls = platform::Lock::try_acquire("work/mt_lock/shared.lock", lk);
                if (!ls.ok() && ls.code != platform::Code::busy) ++fail;
                const std::string p = "work/mt_lock/f_" + std::to_string(tid) + ".dat";
                const std::string payload = "t" + std::to_string(tid) + "_i" + std::to_string(iter);
                if (!platform::durable_replace(p, payload.data(), payload.size()).ok()) ++fail;
                std::string back;
                if (!platform::read_file(p, 1024, back).ok() || back != payload) ++fail;
            }

            // B. Concurrent Process spawn / poll / wait / kill_group
            for (int iter = 0; iter < 3; ++iter) {
                platform::Process proc;
                platform::SpawnOptions sp;
                sp.argv = {self_exe, "child", "exit", "0"};
                if (!platform::Process::spawn(sp, proc).ok()) { ++fail; continue; }
                platform::ExitStatus est;
                if (!proc.wait(est).ok() || est.signaled || est.code != 0) ++fail;
            }

            // C. Concurrent local_pair + send_handle/recv_handle + interface full-duplex Session!
            {
                platform::Handle cs, as;
                if (!platform::local_pair(cs, as).ok()) { ++fail; }
                else {
                    iface::Session s_core(iface::Role::core), s_app(iface::Role::application);
                    std::thread hs_t([&] {
                        (void)s_app.client_handshake(as, iface::Hello{iface::Side::window, 1, 0, 0, iface::schema_build(), 1, 1});
                    });
                    iface::Hello hello;
                    if (!s_core.accept_hello(cs, hello).ok()) ++fail;
                    hs_t.join();

                    // Full-duplex concurrent send + recv on SAME Session object `s_core` vs `s_app`!
                    std::atomic<int> dup_fail{0};
                    std::thread sender_on_core([&] {
                        for (int k = 0; k < 8; ++k) {
                            iface::Message tick;
                            tick.kind = iface::MessageKind::frame_tick;
                            tick.frame_tick = {static_cast<std::uint64_t>(k + 1), 800, 600, 400.0f, 300.0f, 2.0f};
                            if (!s_core.send(cs, tick).ok()) dup_fail.fetch_add(1);
                        }
                    });
                    std::thread sender_on_app([&] {
                        iface::Message rdy;
                        rdy.kind = iface::MessageKind::ready;
                        rdy.ready = {iface::Side::window, "ok"};
                        if (!s_app.send(as, rdy).ok()) dup_fail.fetch_add(1);
                        for (int k = 0; k < 8; ++k) {
                            iface::Message hb;
                            hb.kind = iface::MessageKind::heartbeat;
                            hb.heartbeat = {iface::Side::window, static_cast<std::uint64_t>(k)};
                            if (!s_app.send(as, hb).ok()) dup_fail.fetch_add(1);
                        }
                    });
                    std::thread recver_on_app([&] {
                        for (int k = 0; k < 8; ++k) {
                            iface::Message m;
                            if (!s_app.recv(as, m).ok() || m.kind != iface::MessageKind::frame_tick) dup_fail.fetch_add(1);
                        }
                    });
                    for (int k = 0; k < 9; ++k) {
                        iface::Message m;
                        if (!s_core.recv(cs, m).ok()) dup_fail.fetch_add(1);
                    }
                    sender_on_core.join();
                    sender_on_app.join();
                    recver_on_app.join();
                    fail += dup_fail.load();
                }
            }

            // D. Contended CoreRecord::update across threads
            for (int iter = 0; iter < 5; ++iter) {
                record::Status rs = record::update("work/mt_rec", [&](record::CoreRecord& r) -> record::Status {
                    return record::upsert_held(r, {"h_" + std::to_string(tid), "svc", "tag", static_cast<std::uint64_t>(tid + 1), static_cast<std::uint64_t>(iter + 1), 1, {1, 2}});
                });
                if (!rs.ok() && rs.code != platform::Code::busy) ++fail;
            }

            // E. Concurrent AesOcb seal/open + link::Aes256OcbCipher
            for (int iter = 0; iter < 20; ++iter) {
                std::uint8_t nonce[12] = {};
                nonce[0] = static_cast<std::uint8_t>(tid);
                nonce[1] = static_cast<std::uint8_t>(iter);
                const std::uint8_t pt[32] = {9, 8, 7};
                std::uint8_t ct[32] = {}, out[32] = {}, tag[16] = {};
                if (!shared_ocb.seal(nonce, 12, nullptr, 0, pt, sizeof pt, ct, tag).ok()) ++fail;
                if (!shared_ocb.open(nonce, 12, nullptr, 0, ct, sizeof pt, tag, out).ok()) ++fail;
                if (std::memcmp(pt, out, sizeof pt) != 0) ++fail;
            }

            // F. Per-thread held::Manager open + begin_app + spawn + shutdown
            {
                held::Manager mgr;
                held::Epoch ep = 0;
                if (!mgr.open().ok() || !mgr.begin_app(ep).ok()) ++fail;
                held::SpawnRequest req;
                req.argv = {self_exe, "child", "exit", "0"};
                req.kind = "worker";
                held::HeldInfo info;
                if (!mgr.spawn(req, info).ok()) ++fail;
                if (!mgr.shutdown().ok()) ++fail;
            }

            errs[static_cast<std::size_t>(tid)] = fail;
        });
    }
    for (int tid = 0; tid < kThreads; ++tid) {
        workers[static_cast<std::size_t>(tid)].join();
        CHECK(errs[static_cast<std::size_t>(tid)] == 0);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "run") == 0) return 0;
    if (int child = children::run(argc, argv); child >= 0) return child;
    fs::remove_all("work");
    fs::create_directories("work");
    std::string self_exe;
    CHECK_OK(platform::self_path(self_exe));

#if !defined(_WIN32)
    torture_one_byte_drip_and_eintr_storm();
    torture_scm_rights_msg_ctrunc_and_unexpected();
#endif
    torture_integer_overflow_and_bounds(self_exe);
    torture_multithreaded_tsan_hammer(self_exe);

    fs::remove_all("work");
    return check::finish("core_io_tsan_torture_test");
}
