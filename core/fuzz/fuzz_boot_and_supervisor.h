#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include "boot/boot.h"
#include "fuzz_common.h"
#include "supervisor/supervisor.h"

namespace nexus::core::fuzz {

class FuzzBootClock final : public nexus::core::boot::Clock {
public:
    std::int64_t now_ms() override { return now_; }
    void sleep_ms(int ms) override { now_ += (ms > 0 ? ms : 1); }
    void advance(std::int64_t dt) noexcept { now_ += dt; }

private:
    std::int64_t now_ = 10000;
};

class StopBootObserver final : public nexus::core::boot::Observer {
public:
    explicit StopBootObserver(int stop) { stop_after = stop; }
    void seen(nexus::core::boot::Step, const std::string&, const char*) override {}
};

class MockHeldHost final : public nexus::core::supervisor::HeldHost {
public:
    std::vector<std::string> list_held() const override { return held_; }
    nexus::core::platform::Status lend_to(nexus::core::supervisor::PairId) override { return {}; }
    nexus::core::platform::Status activate(nexus::core::supervisor::PairId) override { return {}; }
    void revoke(nexus::core::supervisor::PairId) override {}
    std::vector<std::string> held_{"h1"};
};

class MockAppPeer final : public nexus::core::supervisor::AppPeer {
public:
    nexus::core::platform::Status start_pair(nexus::core::supervisor::PairId pair, const std::string&,
                                             const std::string&, const std::vector<std::uint8_t>&) override {
        if (fail_start_) {
            return {nexus::core::platform::Code::os, 0, "mock start_pair failure"};
        }
        started_pairs_.push_back(pair);
        return {};
    }
    nexus::core::platform::Status stop_pair(nexus::core::supervisor::PairId) override { return {}; }
    nexus::core::platform::Status request_handover(nexus::core::supervisor::PairId,
                                                   std::vector<std::uint8_t>& out) override {
        out = {1, 2, 3};
        return {};
    }
    void send_frame_tick(nexus::core::supervisor::PairId, std::uint64_t) override {}
    void switch_presentation(nexus::core::supervisor::PairId, std::uint64_t, std::uint64_t) override {}
    void set_idle(nexus::core::supervisor::PairId, bool) override {}
    void poll_events(std::vector<nexus::core::supervisor::AppEvent>& out) override {
        out = std::move(queued_);
        queued_.clear();
    }

    bool fail_start_ = false;
    std::vector<nexus::core::supervisor::PairId> started_pairs_;
    std::vector<nexus::core::supervisor::AppEvent> queued_;
};

class InMemRecordStore final : public nexus::core::supervisor::RecordStore {
public:
    explicit InMemRecordStore(nexus::core::supervisor::SupervisorRecord init) : rec_(std::move(init)) {}
    nexus::core::platform::Status load(nexus::core::supervisor::SupervisorRecord& out) override {
        out = rec_;
        return {};
    }
    nexus::core::platform::Status save(const nexus::core::supervisor::SupervisorRecord& record) override {
        rec_ = record;
        return {};
    }
    bool build_placed(const std::string& root, const std::string& b) const override { return nexus::core::supervisor::FileRecordStore(root).is_placed(b); }
    nexus::core::platform::Status read_build_manifest_info(const std::string& root, const std::string& b, nexus::core::supervisor::ManifestInfo& o) const override { return nexus::core::supervisor::FileRecordStore(root).read_manifest_info(b, o); }
    nexus::core::platform::Status verify_build_placed(const std::string& root, const std::string& b, nexus::core::supervisor::PackageVerifier& v) const override { return nexus::core::supervisor::FileRecordStore(root).verify_placed_package(b, v); }

private:
    nexus::core::supervisor::SupervisorRecord rec_;
};

inline void write_raw_file(const std::string& path, const void* data, std::size_t size) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (f && data && size > 0) f.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
}

inline std::string sanitize_id_from_bytes(const std::vector<std::uint8_t>& b, const char* fallback_id) {
    if (b.size() >= 16 && b.size() <= 64) {
        bool ok = true;
        for (std::uint8_t c : b) {
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
                ok = false;
                break;
            }
        }
        if (ok) return std::string(reinterpret_cast<const char*>(b.data()), b.size());
    }
    return fallback_id;
}

inline void fuzz_boot_and_supervisor_one(const std::uint8_t* data, std::size_t size, const std::string& scratch_root) {
    namespace fs = std::filesystem;
    using namespace nexus::core::platform;
    namespace boot = nexus::core::boot;
    namespace sup = nexus::core::supervisor;

    ByteReader r(data, size);
    const std::uint8_t mode = r.u8();
    const std::uint8_t sub = mode % 3u;
    std::error_code ec;

    if (sub == 0) {
        // ---- Sub-mode 0: core::boot link/mark files, install, mark_good, service_text, launch decisions ----
        const std::string boot_root = scratch_root + "/boot";
        const std::string id1 = "0123456789abcdef";
        const std::string id2 = "fedcba9876543210";
        fs::create_directories(boot_root + "/cores/" + id1, ec);
        fs::create_directories(boot_root + "/cores/" + id2, ec);

        // Clean fixed slots without recursive tree walk.
        for (const char* rel : {"/current", "/fallback"}) fs::remove(boot_root + rel, ec);
        for (const std::string& id : {id1, id2}) {
            for (const char* mk : {"/tried", "/good", "/refused"}) fs::remove(boot_root + "/cores/" + id + mk, ec);
        }

        const auto cur_bytes = r.take_bytes(std::min<std::size_t>(r.remaining(), 96u));
        const auto fb_bytes = r.take_bytes(std::min<std::size_t>(r.remaining(), 96u));
        if (mode & 0x04u) {
            write_raw_file(boot_root + "/current", cur_bytes.data(), cur_bytes.size());
        } else if (mode & 0x08u) {
            const std::string s = id1 + "\n";
            write_raw_file(boot_root + "/current", s.data(), s.size());
        }
        if (mode & 0x10u) {
            write_raw_file(boot_root + "/fallback", fb_bytes.data(), fb_bytes.size());
        } else if (mode & 0x20u) {
            const std::string s = id2 + "\n";
            write_raw_file(boot_root + "/fallback", s.data(), s.size());
        }

        const std::uint8_t mark_bits = r.u8();
        const std::string dummy_bin = "not-an-elf";
        write_raw_file(boot_root + "/cores/" + id1 + "/core", dummy_bin.data(), dummy_bin.size());
        write_raw_file(boot_root + "/cores/" + id2 + "/core", dummy_bin.data(), dummy_bin.size());
        if (mark_bits & 1u) write_raw_file(boot_root + "/cores/" + id1 + "/tried", "tried\n", 6);
        if (mark_bits & 2u) write_raw_file(boot_root + "/cores/" + id1 + "/good", "good\n", 5);
        if (mark_bits & 4u) write_raw_file(boot_root + "/cores/" + id1 + "/refused", "ref\n", 4);
        if (mark_bits & 8u) write_raw_file(boot_root + "/cores/" + id2 + "/tried", "tried\n", 6);
        if (mark_bits & 16u) write_raw_file(boot_root + "/cores/" + id2 + "/good", "good\n", 5);
        if (mark_bits & 32u) write_raw_file(boot_root + "/cores/" + id2 + "/refused", "ref\n", 4);

        const std::string fuzz_id(reinterpret_cast<const char*>(cur_bytes.data()), cur_bytes.size());
        if ((mark_bits & 0xC0u) == 0xC0u) {
            (void)boot::mark_good(boot_root, fuzz_id);
            (void)boot::mark_good(boot_root, id1);
        }

        const auto exe_bytes = r.take_bytes(std::min<std::size_t>(r.remaining(), 256u));
        if ((mark_bits & 0xC0u) == 0u) {
            const std::string exe_path = scratch_root + "/candidate_bin";
            write_raw_file(exe_path, exe_bytes.data(), exe_bytes.size());
            std::string installed_id;
            StopBootObserver install_obs(1 + static_cast<int>(mark_bits & 1u));
            (void)boot::install(boot_root, exe_path, installed_id, (mode & 0x40u) ? &install_obs : nullptr);
            if (!installed_id.empty() && installed_id != id1 && installed_id != id2) {
                fs::remove_all(boot_root + "/cores/" + installed_id, ec);
            }
        }

        FuzzBootClock bclock;
        ExitStatus ended;
        boot::LaunchOptions lopts;
        lopts.deadline_ms = (mode & 0x80u) ? -1 : 50;
        lopts.poll_ms = (mark_bits & 64u) ? 0 : 10;
        StopBootObserver launch_obs(1);
        (void)boot::launch(boot_root, bclock, lopts, ended, &launch_obs);

        std::string svc_out;
        (void)boot::service_text((mode & 0x80u) ? boot::Service::launchd : boot::Service::systemd, "/" + fuzz_id,
                                 "/" + std::string(reinterpret_cast<const char*>(fb_bytes.data()), fb_bytes.size()),
                                 svc_out);
    } else if (sub == 1) {
        // ---- Sub-mode 1: supervisor record & manifest disk parsing + sampled save/place_package ----
        const std::string sup_root = scratch_root + "/sup";
        const std::string bid_a = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
        const std::string bid_b = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
        fs::create_directories(sup_root + "/supervisor", ec);
        fs::create_directories(sup_root + "/apps/" + bid_a, ec);

        const auto rec_bytes = r.take_bytes(std::min<std::size_t>(r.remaining(), 2048u));
        const auto man_bytes = r.take_bytes(std::min<std::size_t>(r.remaining(), 512u));

        write_raw_file(sup_root + "/record", rec_bytes.data(), rec_bytes.size());
        write_raw_file(sup_root + "/apps/" + bid_a + "/manifest", man_bytes.data(), man_bytes.size());
        write_raw_file(sup_root + "/apps/" + bid_a + "/placed", "ok\n", 3);
        write_raw_file(sup_root + "/apps/" + bid_a + "/server", "srv", 3);
        write_raw_file(sup_root + "/apps/" + bid_a + "/window", "win", 3);

        sup::FileRecordStore store(sup_root);
        sup::SupervisorRecord parsed_rec;
        (void)store.load(parsed_rec);
        sup::SchemaVersion ver{};
        (void)store.read_manifest_version(bid_a, ver);
        (void)store.is_placed(bid_a);
        if ((mode & 0x1Cu) == 0u) (void)store.save(parsed_rec);

        if (!rec_bytes.empty()) {
            const std::string mut_id = sanitize_id_from_bytes(rec_bytes, bid_a.c_str());
            std::string structured = "NXSUP1\n";
            structured += "last_good " + mut_id + "\n";
            structured += "probation " + ((mode & 0x04u) ? bid_b : std::string("-")) + "\n";
            structured += "rescue_build -\n";
            structured += "rescue_reason 6f6b\n";
            structured += "next_frame_seq " + std::to_string(1u + (mode & 0xFFu)) + "\n";
            structured += "shun " + bid_b + " 100 626164\n";
            structured += "held 6831\n";
            structured += "handover 010203\n";
            write_raw_file(sup_root + "/record", structured.data(), structured.size());
            (void)store.load(parsed_rec);
        }

        if ((mode & 0x1Cu) == 0x04u) {
            sup::AppPackage pkg_a{{1u + (mode & 1u), (mode >> 2) & 3u},
                                  1, 1,
                                  std::string(reinterpret_cast<const char*>(man_bytes.data()),
                                              std::min<std::size_t>(man_bytes.size(), 64u)),
                                  "window-a",
                                  {}};
            std::string placed_a;
            (void)sup::place_package(sup_root, store, sup::default_verifier(), pkg_a, placed_a);
            if (!placed_a.empty() && placed_a != bid_a) {
                fs::remove_all(sup_root + "/apps/" + placed_a, ec);
            }
        }
    } else {
        // ---- Sub-mode 2: Supervisor state machine transitions (pre-staged apps + InMemRecordStore) ----
        const std::string sup_root = scratch_root + "/sup_sm";
        const std::string placed_a = "1111111111111111111111111111111111111111111111111111111111111111";
        const std::string placed_b_def = "2222222222222222222222222222222222222222222222222222222222222222";
        if (!fs::exists(sup_root + "/apps/" + placed_a + "/placed", ec)) {
            fs::create_directories(sup_root + "/apps/" + placed_a, ec);
            write_raw_file(sup_root + "/apps/" + placed_a + "/placed", "ok\n", 3);
            write_raw_file(sup_root + "/apps/" + placed_a + "/server", "srv-a", 5);
            write_raw_file(sup_root + "/apps/" + placed_a + "/window", "win-a", 5);
            write_raw_file(sup_root + "/apps/" + placed_a + "/manifest", "NXAPP1\nschema 1 0\n", 18);

            fs::create_directories(sup_root + "/apps/" + placed_b_def, ec);
            write_raw_file(sup_root + "/apps/" + placed_b_def + "/placed", "ok\n", 3);
            write_raw_file(sup_root + "/apps/" + placed_b_def + "/server", "srv-b", 5);
            write_raw_file(sup_root + "/apps/" + placed_b_def + "/window", "win-b", 5);
            write_raw_file(sup_root + "/apps/" + placed_b_def + "/manifest", "NXAPP1\nschema 1 0\n", 18);
        }

        sup::SupervisorRecord init_rec;
        if (mode & 0x04u) init_rec.last_good = placed_a;
        if (mode & 0x08u) init_rec.probation = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

        InMemRecordStore mem_store(init_rec);
        MockHeldHost held;
        MockAppPeer peer;
        FuzzBootClock sclock;
        sup::Options sopts;
        sopts.check_timeout_ms = 500;
        sopts.probation_ms = 1000;
        sopts.heartbeat_timeout_ms = 200;
        sopts.crash_loop_limit = 2;

        sup::Supervisor supervisor(sup_root, mem_store, held, peer, sclock, sopts);
        (void)supervisor.start();

        std::string placed_b = placed_b_def;
        bool cleanup_b = false;
        if ((mode & 0x30u) == 0u) {
            const auto srv_bytes = r.take_bytes(std::min<std::size_t>(r.remaining(), 64u));
            sup::AppPackage pkg_b{{1u + ((mode >> 4) & 1u), (mode >> 5) & 3u},
                                  1, 1,
                                  std::string(reinterpret_cast<const char*>(srv_bytes.data()), srv_bytes.size()),
                                  "window-b",
                                  {}};
            if (supervisor.place(pkg_b, placed_b).ok()) {
                cleanup_b = (placed_b != placed_a && placed_b != placed_b_def);
            } else {
                placed_b = placed_b_def;
            }
        }
        (void)supervisor.swap(placed_b);

        for (int i = 0; i < 12 && !r.empty(); ++i) {
            const std::uint8_t ev = r.u8();
            const std::uint8_t kind = ev % 8u;
            const sup::PairId pid = (ev & 0x08u) ? supervisor.snapshot().candidate_pair
                                                 : supervisor.snapshot().last_good_pair;
            if (pid != 0) {
                sup::AppEvent ae;
                ae.pair = pid;
                ae.role = (ev & 0x10u) ? sup::AppRole::window : sup::AppRole::server;
                ae.kind = static_cast<sup::AppEvent::Kind>(kind);
                ae.version = {1, 0};
                ae.surface_handle = 100u + static_cast<std::uint64_t>(i);
                ae.frame_number = supervisor.snapshot().next_frame_seq;
                ae.bytes = {1, 2, 3};
                ae.exit_status = {false, 1};
                ae.detail = "fuzz";
                peer.queued_.push_back(std::move(ae));
            }
            sclock.advance(100);
            (void)supervisor.step();
            if (ev & 0x20u) supervisor.on_frame_tick();
            if ((ev & 0xC0u) == 0xC0u) (void)supervisor.rollback_to(placed_a);
            if ((ev & 0xC0u) == 0x80u) (void)supervisor.unshun(placed_b);
        }
        if (mode & 0x40u) (void)supervisor.enter_rescue("fuzz rescue");
        const sup::StatusSnapshot snap = supervisor.snapshot();
        (void)snap.phase;
        if (cleanup_b) fs::remove_all(sup_root + "/apps/" + placed_b, ec);
    }
}

}  // namespace nexus::core::fuzz
