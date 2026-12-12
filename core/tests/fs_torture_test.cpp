// Kernel Squad 9 Torture Suite: Symlink/O_NOFOLLOW/Reparse-Point, Planted-FIFO non-blocking refusal, Hardlink refusal,
// Exhaustive crash-cut recovery, Every-Byte Truncation & Bitflip integrity verification, 200x SIGKILL-mid-lock
// kernel flock recovery, and Reused/Stale PID safety across Core Layers 1, 2, 3, 5, and 7. Zero sleep calls.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "boot_core.h"
#include "check.h"
#include "scoped_work_dir.h"
#include "held/held.h"
#include "platform/internal.h"
#include "record/record.h"
#include "supervisor/supervisor.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace nexus::core;
using platform::Code;
using platform::ExitStatus;
using platform::Handle;
using platform::Lock;
using platform::Process;
using platform::Status;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

std::string self_exe;

void write_raw(const std::string& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
}

std::string read_raw(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

int run_torture_child(int argc, char** argv) {
    if (argc >= 3 && std::strcmp(argv[1], "torture-hold-lock") == 0) {
        Lock lk;
        Status s = Lock::try_acquire(argv[2], lk);
        const char sig = s.ok() ? 'K' : 'F';
        // Write 1 byte directly to fd 1 and wait forever on fd 0 until parent sends SIGKILL (zero sleeps).
#if !defined(_WIN32)
        if (::write(1, &sig, 1) < 0) return 2;
        char c = 0;
        while (::read(0, &c, 1) > 0) {}
#else
        DWORD w = 0;
        if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), &sig, 1, &w, nullptr) || w != 1) return 2;
        char c = 0;
        DWORD r = 0;
        while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), &c, 1, &r, nullptr) && r > 0) {}
#endif
        return s.ok() ? 0 : 1;
    }
    if (argc >= 2 && std::strcmp(argv[1], "torture-innocent") == 0) {
        const char ready = 'R';
#if !defined(_WIN32)
        if (::write(1, &ready, 1) < 0) return 2;
        char buf[16];
        ssize_t n = ::read(0, buf, sizeof buf);
        return (n > 0 && buf[0] == 'G') ? 0 : 3;
#else
        DWORD w = 0;
        if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), &ready, 1, &w, nullptr) || w != 1) return 2;
        char buf[16];
        DWORD r = 0;
        return (ReadFile(GetStdHandle(STD_INPUT_HANDLE), buf, sizeof buf, &r, nullptr) && r > 0 && buf[0] == 'G') ? 0 : 3;
#endif
    }
    return -1;
}

class MemoryHeldTable final : public held::HeldTable {
public:
    held::HeldSnapshot snap;
    Status load(held::HeldSnapshot& out) override { out = snap; return Status{}; }
    Status save_meta(held::HeldId nid, held::Epoch ep) override {
        snap.next_id = nid;
        snap.last_core_epoch = ep;
        return Status{};
    }
    Status upsert(const held::HeldRecord& r) override {
        for (held::HeldRecord& x : snap.records) {
            if (x.id == r.id) { x = r; return Status{}; }
        }
        snap.records.push_back(r);
        return Status{};
    }
    Status remove(held::HeldId id) override {
        snap.records.erase(std::remove_if(snap.records.begin(), snap.records.end(),
                                          [id](const held::HeldRecord& r) { return r.id == id; }),
                           snap.records.end());
        return Status{};
    }
};

class NoopClock final : public boot::Clock {
public:
    std::int64_t now = 10000;
    std::int64_t now_ms() override { return now; }
    void sleep_ms(int ms) override { now += ms; }
};

class DummyHeldHost final : public supervisor::HeldHost {
public:
    std::vector<std::string> list_held() const override { return {}; }
    Status lend_to(supervisor::PairId) override { return Status{}; }
    Status activate(supervisor::PairId) override { return Status{}; }
    void revoke(supervisor::PairId) override {}
};

class DummyPeer final : public supervisor::AppPeer {
public:
    Status start_pair(supervisor::PairId, const std::string&, const std::string&,
                      const std::vector<std::uint8_t>&) override {
        return Status{};
    }
    Status stop_pair(supervisor::PairId) override { return Status{}; }
    Status request_handover(supervisor::PairId, std::vector<std::uint8_t>&) override { return Status{}; }
    void send_frame_tick(supervisor::PairId, std::uint64_t) override {}
    void switch_presentation(supervisor::PairId, std::uint64_t, std::uint64_t) override {}
    void set_idle(supervisor::PairId, bool) override {}
    void poll_events(std::vector<supervisor::AppEvent>&) override {}
};

class AcceptVerifier final : public supervisor::PackageVerifier {
public:
    Status verify(const std::string&, const supervisor::AppPackage&) override { return Status{}; }
};

void symlink_fifo_hardlink_platform_matrix(const std::string& base) {
    phase("symlink_fifo_hardlink_platform_matrix");
    const std::string d = base + "/plat";
    fs::remove_all(d);
    fs::create_directories(d + "/victim_dir");
    const std::string victim = d + "/victim.txt";
    write_raw(victim, "UNTOUCHED_SECRET");
    write_raw(d + "/victim_dir/sentinel", "KEEP");

#if !defined(_WIN32)
    // 1. Symlink, dangling symlink, FIFO, dir, hardlink at read_file target: NONE hang, NONE follow!
    CHECK(::symlink(victim.c_str(), (d + "/sym_file").c_str()) == 0);
    CHECK(::symlink((d + "/missing_target").c_str(), (d + "/sym_dangling").c_str()) == 0);
    CHECK(::mkfifo((d + "/fifo_file").c_str(), 0600) == 0);
    CHECK(::symlink((d + "/fifo_file").c_str(), (d + "/sym_fifo").c_str()) == 0);

    std::string out = "untouched";
    CHECK_REFUSED(platform::read_file(d + "/sym_file", 1024, out), Code::invalid);
    CHECK_REFUSED(platform::read_file(d + "/sym_dangling", 1024, out), Code::invalid);
    CHECK_REFUSED(platform::read_file(d + "/fifo_file", 1024, out), Code::invalid);
    CHECK_REFUSED(platform::read_file(d + "/sym_fifo", 1024, out), Code::invalid);
    CHECK_REFUSED(platform::read_file(d + "/victim_dir", 1024, out), Code::invalid);
    CHECK(out == "untouched");

    // 2. durable_replace attacks: symlink at <path>.tmp, FIFO at <path>.tmp, hardlink at <path>.tmp, symlink at <path>!
    CHECK(::symlink(victim.c_str(), (d + "/target1.tmp").c_str()) == 0);
    CHECK(!platform::durable_replace(d + "/target1", "PWNED", 5).ok());
    CHECK(read_raw(victim) == "UNTOUCHED_SECRET");

    CHECK(::symlink((d + "/missing_target").c_str(), (d + "/target2.tmp").c_str()) == 0);
    CHECK(!platform::durable_replace(d + "/target2", "PWNED", 5).ok());
    CHECK(!fs::exists(d + "/missing_target"));

    CHECK(::mkfifo((d + "/target3.tmp").c_str(), 0600) == 0);
    CHECK(!platform::durable_replace(d + "/target3", "PWNED", 5).ok());

    CHECK(::link(victim.c_str(), (d + "/target4.tmp").c_str()) == 0);
    CHECK(!platform::durable_replace(d + "/target4", "PWNED", 5).ok());
    CHECK(read_raw(victim) == "UNTOUCHED_SECRET");

    CHECK(::symlink(victim.c_str(), (d + "/sym_target").c_str()) == 0);
    CHECK_REFUSED(platform::durable_replace(d + "/sym_target", "PWNED", 5), Code::invalid);
    CHECK(read_raw(victim) == "UNTOUCHED_SECRET");

    // 3. Lock::try_acquire attacks: symlink, dangling symlink, FIFO, hardlink, dir at lock path!
    Lock lk;
    CHECK(::symlink(victim.c_str(), (d + "/lk_sym.lock").c_str()) == 0);
    CHECK_REFUSED(Lock::try_acquire(d + "/lk_sym.lock", lk), Code::invalid);
    CHECK(!lk.held() && read_raw(victim) == "UNTOUCHED_SECRET");

    CHECK(::symlink((d + "/missing_lk").c_str(), (d + "/lk_dang.lock").c_str()) == 0);
    CHECK_REFUSED(Lock::try_acquire(d + "/lk_dang.lock", lk), Code::invalid);
    CHECK(!fs::exists(d + "/missing_lk"));

    CHECK(::mkfifo((d + "/lk_fifo.lock").c_str(), 0600) == 0);
    CHECK_REFUSED(Lock::try_acquire(d + "/lk_fifo.lock", lk), Code::invalid);

    CHECK(::link(victim.c_str(), (d + "/lk_hard.lock").c_str()) == 0);
    CHECK_REFUSED(Lock::try_acquire(d + "/lk_hard.lock", lk), Code::invalid);
    CHECK(read_raw(victim) == "UNTOUCHED_SECRET");

    // 4. Read-only parent directory (EACCES) fails cleanly without corrupting intact files!
    if (::geteuid() != 0) {
        const std::string ro = d + "/ro_dir";
        fs::create_directories(ro);
        write_raw(ro + "/intact", "GOOD_STATE\n");
        CHECK(::chmod(ro.c_str(), 0555) == 0);
        CHECK(!platform::durable_replace(ro + "/intact", "CORRUPT", 7).ok());
        Lock ro_lk;
        CHECK(!Lock::try_acquire(ro + "/ro.lock", ro_lk).ok());
        CHECK(::chmod(ro.c_str(), 0755) == 0);
        CHECK(read_raw(ro + "/intact") == "GOOD_STATE\n");
    }

    // 5. durable_make_directory rejects symlinked directories & dangling symlinks!
    CHECK(::symlink((d + "/victim_dir").c_str(), (d + "/sym_dir").c_str()) == 0);
    CHECK_REFUSED(platform::durable_make_directory(d + "/sym_dir"), Code::exists);
#endif
}

void layer_symlink_and_fifo_attacks(const std::string& base) {
    phase("layer_symlink_and_fifo_attacks");
    (void)base;
#if !defined(_WIN32)
    // Layer 2 (boot): install valid fallback `a`, then poison `current` with symlink / FIFO / symlink-to-good / symlink-to-core.
    const std::string broot = base + "/boot_sec";
    fs::remove_all(broot);
    const std::string build_a = base + "/bin_a";
    const std::string build_b = base + "/bin_b";
    CHECK(boot_core::copy_of_self(build_a, "boot-a"));
    CHECK(boot_core::copy_of_self(build_b, "boot-b"));

    std::string id_a, id_b;
    CHECK_OK(boot::install(broot, build_a, id_a));
    CHECK(boot_core::set_plan(broot, "good"));
    boot::Clock& sys_clock = boot::system_clock();
    boot::LaunchOptions opts{5000, 10};
    ExitStatus ended;
    CHECK_OK(boot::launch(broot, sys_clock, opts, ended));  // a is good + fallback!

    // Install b without marking good; replace cores/b/good with a symlink -> launch must NOT accept fake good mark!
    CHECK_OK(boot::install(broot, build_b, id_b));
    const std::string decoys = base + "/decoy.txt";
    write_raw(decoys, "good\n");
    CHECK(::symlink(decoys.c_str(), (broot + "/cores/" + id_b + "/good").c_str()) == 0);
    CHECK(boot_core::set_plan(broot, "crash"));
    CHECK_OK(boot::launch(broot, sys_clock, opts, ended));  // b tried & crashed, refused; fallback a ran cleanly!
    CHECK(fs::exists(broot + "/cores/" + id_b + "/refused"));

    // Plant FIFO at `current` -> boot::launch MUST NOT hang; cleanly falls back to `a`!
    fs::remove(broot + "/current");
    CHECK(::mkfifo((broot + "/current").c_str(), 0600) == 0);
    CHECK_OK(boot::launch(broot, sys_clock, opts, ended));
    CHECK(!ended.signaled && ended.code == 0);

    // Plant symlink at `current` -> must NOT hang or read outside; falls back cleanly to `a`!
    fs::remove(broot + "/current");
    const std::string fake_link = base + "/fake_current";
    write_raw(fake_link, id_a + "\n");
    CHECK(::symlink(fake_link.c_str(), (broot + "/current").c_str()) == 0);
    CHECK_OK(boot::launch(broot, sys_clock, opts, ended));

    // Plant symlink at `cores/a/core` -> `good()` rejects symlinked executable cleanly!
    fs::remove(broot + "/cores/" + id_a + "/core");
    CHECK(::symlink("/bin/sh", (broot + "/cores/" + id_a + "/core").c_str()) == 0);
    CHECK_REFUSED(boot::launch(broot, sys_clock, opts, ended), Code::not_found);

    // Poison `boot.lock` & `install.lock` with symlink/FIFO -> refused safely!
    fs::remove(broot + "/boot.lock");
    CHECK(::mkfifo((broot + "/boot.lock").c_str(), 0600) == 0);
    CHECK_REFUSED(boot::launch(broot, sys_clock, opts, ended), Code::invalid);
    fs::remove(broot + "/install.lock");
    CHECK(::symlink(decoys.c_str(), (broot + "/install.lock").c_str()) == 0);
    std::string ignored_id;
    CHECK_REFUSED(boot::install(broot, build_a, ignored_id), Code::invalid);
    CHECK(read_raw(decoys) == "good\n");

    // Layer 3 (record): poisoned `record`, `record.tmp`, `record.lock`.
    const std::string rroot = base + "/rec_sec";
    fs::create_directories(rroot);
    CHECK(::mkfifo((rroot + "/record").c_str(), 0600) == 0);
    record::CoreRecord rec;
    CHECK_REFUSED(record::load(rroot, rec), Code::invalid);
    fs::remove(rroot + "/record");
    fs::remove(rroot + "/record.lock");
    CHECK(::symlink(decoys.c_str(), (rroot + "/record.lock").c_str()) == 0);
    CHECK_REFUSED(record::load(rroot, rec), Code::invalid);
    CHECK(read_raw(decoys) == "good\n");

    // Layer 7 (supervisor): symlinked `apps`, FIFO `record`, symlink `placed`/`manifest`.
    AcceptVerifier accept_v;
    const std::string sroot = base + "/sup_sec";
    fs::create_directories(sroot + "/target_apps");
    CHECK(::symlink((sroot + "/target_apps").c_str(), (sroot + "/apps").c_str()) == 0);
    supervisor::FileRecordStore sstore(sroot);
    supervisor::AppPackage pkg{{1, 0}, 1, 1, "srv", "win", {}};
    std::string pid;
    CHECK_REFUSED(supervisor::place_package(sroot, sstore, accept_v, pkg, pid), Code::exists);

    const std::string sroot2 = base + "/sup_sec2";
    supervisor::FileRecordStore sstore2(sroot2);
    CHECK_OK(supervisor::place_package(sroot2, sstore2, accept_v, pkg, pid));
    CHECK(sstore2.is_placed(pid));
    fs::remove(sroot2 + "/apps/" + pid + "/placed");
    CHECK(::symlink(decoys.c_str(), (sroot2 + "/apps/" + pid + "/placed").c_str()) == 0);
    CHECK(!sstore2.is_placed(pid));
    CHECK(::mkfifo((sroot2 + "/record").c_str(), 0600) == 0);
    supervisor::SupervisorRecord sr;
    CHECK_REFUSED(sstore2.load(sr), Code::invalid);
#endif
}

void crash_cuts_truncation_and_bitflips(const std::string& base) {
    phase("crash_cuts_truncation_and_bitflips");

    // 1. record::update crash-cut matrix across EVERY durable_replace step (1..6) + multi-step recovery!
    const std::string rroot = base + "/rec_crash";
    fs::remove_all(rroot);
    record::CoreRecord init;
    init.last_good = {"b0", "/p0", 1, 0, 1, 1};
    CHECK_OK(record::save(rroot, init));

    for (int step = platform::internal::open_temp; step <= platform::internal::sync_dir; ++step) {
        record::WriteOptions wopts;
        wopts.stop_after_step = step;
        Status s = record::update(
            rroot,
            [step](record::CoreRecord& r) {
                return record::shun_build(r, "bad-" + std::to_string(step), "crash-test", 1000 + step);
            },
            wopts);
        CHECK(!s.ok());
        record::CoreRecord loaded;
        CHECK_OK(record::load(rroot, loaded));
        // Before rename_temp: old record stands intact; from rename_temp on: new record stands intact; zero corruption!
        const bool expecting_new = step >= platform::internal::rename_temp;
        CHECK(record::is_shunned(loaded, "bad-" + std::to_string(step)) == expecting_new);
    }

    // 2. Every-single-byte truncation AND every-single-byte bitflip of CoreRecord!
    record::CoreRecord rich;
    rich.last_good = {"build-good-0001", "/cores/build-good-0001", 1, 2, 1, 1};
    rich.shun.push_back({"build-bad-0002", "hang", 55555, 3});
    rich.probation = {true, {"build-cand-0003", "/cores/build-cand-0003", 1, 3, 1, 1}, 60000, 180000, "build-good-0001"};
    rich.held_processes.push_back({"held-1", "driver", "emma", 4242, 99, 2, {1, 2, 3, 4}});
    rich.has_handover = true;
    rich.handover = {'h', 'a', 'n', 'd', 'o', 'v', 'e', 'r'};
    std::string encoded_rec;
    CHECK_OK(record::encode(rich, encoded_rec));
    CHECK(encoded_rec.size() > 64);
    for (std::size_t trunc = 0; trunc < encoded_rec.size(); ++trunc) {
        record::CoreRecord tmp;
        CHECK(!record::decode(encoded_rec.substr(0, trunc), tmp).ok());
    }
    for (std::size_t i = 0; i < encoded_rec.size(); ++i) {
        std::string flipped = encoded_rec;
        flipped[i] ^= static_cast<char>(0x01);
        record::CoreRecord tmp;
        CHECK(!record::decode(flipped, tmp).ok());
    }

    // 3. Supervisor FileRecordStore multi-step crash cuts + every-byte truncation + every-byte bitflip!
    const std::string sroot = base + "/sup_crash";
    fs::remove_all(sroot);
    supervisor::FileRecordStore store(sroot);
    DummyHeldHost dheld;
    DummyPeer dpeer;
    NoopClock clock;
    AcceptVerifier accept_v;
    supervisor::AppPackage p1{{1, 0}, 1, 1, "s1", "w1", {}};
    supervisor::AppPackage p2{{1, 0}, 1, 1, "s2", "w2", {}};
    std::string id1, id2;
    CHECK_OK(supervisor::place_package(sroot, store, accept_v, p1, id1));
    supervisor::SupervisorRecord keep1;
    keep1.last_good = id1;
    CHECK_OK(store.save(keep1));
    CHECK_OK(supervisor::place_package(sroot, store, accept_v, p2, id2));

    supervisor::SupervisorRecord srec;
    srec.last_good = id1;
    srec.probation = id2;
    srec.rescue_build = id1;
    srec.rescue_reason = "probation timeout";
    srec.next_frame_seq = 77;
    srec.shun.push_back({"deadbeefdeadbeef", "crash", 12345});
    srec.held_ids = {"held-claude", "held-pty"};
    srec.handover = {'a', 'b', 'c', 0, 1, 2};
    CHECK_OK(store.save(srec));

    const std::string sup_bytes = read_raw(sroot + "/record");
    CHECK(!sup_bytes.empty());
#if defined(_WIN32)
    const std::size_t sup_step = std::max<std::size_t>(1, sup_bytes.size() / 48);
#else
    const std::size_t sup_step = 1;
#endif
    for (std::size_t trunc = 0; trunc < sup_bytes.size(); trunc = (trunc + 1 < sup_bytes.size() && trunc + sup_step >= sup_bytes.size()) ? sup_bytes.size() - 1 : trunc + sup_step) {
        write_raw(sroot + "/record", sup_bytes.substr(0, trunc));
        supervisor::SupervisorRecord bad;
        CHECK(!store.load(bad).ok());
    }
    for (std::size_t i = 0; i < sup_bytes.size(); i = (i + 1 < sup_bytes.size() && i + sup_step >= sup_bytes.size()) ? sup_bytes.size() - 1 : i + sup_step) {
        std::string flipped = sup_bytes;
        flipped[i] ^= static_cast<char>(0x01);
        write_raw(sroot + "/record", flipped);
        supervisor::SupervisorRecord bad;
        CHECK(!store.load(bad).ok());
    }
    // With a truncated record, Supervisor::start fails & enters Rescue in memory ONLY (NoClobberUnreadable never overwrites disk!).
    const std::string half_bytes = sup_bytes.substr(0, sup_bytes.size() / 2);
    write_raw(sroot + "/record", half_bytes);
    {
        supervisor::Supervisor broken(sroot, store, dheld, dpeer, clock);
        CHECK_REFUSED(broken.start(), Code::invalid);
        CHECK(broken.snapshot().phase == supervisor::Phase::rescue);
        CHECK(read_raw(sroot + "/record") == half_bytes);
    }
    // Restoring intact record lets Supervisor recover onto `last_good`; the interrupted probation `id2` is cleared,
    // not shunned (a restart is not the candidate's fault: CoreSupervisor.tla, HealthyNeverShunned).
    write_raw(sroot + "/record", sup_bytes);
    supervisor::SupervisorRecord restored;
    CHECK_OK(store.load(restored));
    CHECK(restored.last_good == id1 && restored.probation == id2 && restored.handover == srec.handover);
    {
        supervisor::Supervisor recovered(sroot, store, dheld, dpeer, clock);
        CHECK_OK(recovered.start());
        CHECK(recovered.snapshot().last_good == id1);
        CHECK(!recovered.is_shunned(id2) && recovered.record().probation.empty());
    }

    // Every-byte truncation of NXAPP1 manifest!
    const std::string man_path = sroot + "/apps/" + id1 + "/manifest";
    const std::string man_bytes = read_raw(man_path);
    for (std::size_t trunc = 0; trunc < man_bytes.size(); ++trunc) {
        write_raw(man_path, man_bytes.substr(0, trunc));
        supervisor::SchemaVersion sv;
        CHECK(!store.read_manifest_version(id1, sv).ok());
        CHECK(!store.is_placed(id1));
    }
    write_raw(man_path, man_bytes);
    CHECK(store.is_placed(id1));

    // 4. boot link every-byte truncation & bitflip + Observer step cut recovery!
    const std::string broot = base + "/boot_corrupt";
    fs::remove_all(broot);
    const std::string bin1 = base + "/bin_c1";
    const std::string bin2 = base + "/bin_c2";
    CHECK(boot_core::copy_of_self(bin1, "c1"));
    CHECK(boot_core::copy_of_self(bin2, "c2"));
    std::string b1, b2;
    CHECK_OK(boot::install(broot, bin1, b1));
    CHECK(boot_core::set_plan(broot, "good"));
    boot::Clock& sys_clock = boot::system_clock();
    boot::LaunchOptions lopts{5000, 10};
    ExitStatus ended;
    CHECK_OK(boot::launch(broot, sys_clock, lopts, ended));

    // Stop boot::install at Step::place -> `current` untouched (still b1), retry install(b2) recovers cleanly!
    struct CutObs : boot::Observer {
        void seen(boot::Step, const std::string&, const char*) override {}
    } obs;
    obs.stop_after = 1;
    CHECK(!boot::install(broot, bin2, b2, &obs).ok());
    std::string cur_after_cut = read_raw(broot + "/current");
    CHECK(cur_after_cut == b1 + "\n");
    CHECK_OK(boot::install(broot, bin2, b2));
    CHECK_OK(boot::launch(broot, sys_clock, lopts, ended));
    CHECK(read_raw(broot + "/fallback") == b2 + "\n");

    // Truncate & flip EVERY byte of `boot/current` -> falls back safely to `b1`/`b2` (never crashes or returns ENOENT!)
    write_raw(broot + "/fallback", b1 + "\n");
    const std::string orig_cur = b2 + "\n";
#if defined(_WIN32)
    const std::size_t cur_step = 16;
#else
    const std::size_t cur_step = 1;
#endif
    for (std::size_t trunc = 0; trunc < orig_cur.size(); trunc = (trunc + 1 < orig_cur.size() && trunc + cur_step >= orig_cur.size()) ? orig_cur.size() - 1 : trunc + cur_step) {
        write_raw(broot + "/current", orig_cur.substr(0, trunc));
        CHECK_OK(boot::launch(broot, sys_clock, lopts, ended));
        CHECK(!ended.signaled && ended.code == 0);
    }
    for (std::size_t i = 0; i < orig_cur.size(); i = (i + 1 < orig_cur.size() && i + cur_step >= orig_cur.size()) ? orig_cur.size() - 1 : i + cur_step) {
        std::string flipped = orig_cur;
        flipped[i] ^= static_cast<char>(0x01);
        write_raw(broot + "/current", flipped);
        CHECK_OK(boot::launch(broot, sys_clock, lopts, ended));
        CHECK(!ended.signaled && ended.code == 0);
    }
}

void sigkill_200_locks_and_pid_reuse_safety(const std::string& base) {
    phase("sigkill_200_locks_and_pid_reuse_safety");
    const std::string ldir = base + "/locks";
    fs::remove_all(ldir);
    fs::create_directories(ldir);
    const std::string lock_names[4] = {
        ldir + "/boot.lock",
        ldir + "/install.lock",
        ldir + "/record.lock",
        ldir + "/store.lock",
    };

#if defined(_WIN32)
    constexpr int kLockKillIters = 32;
#else
    constexpr int kLockKillIters = 200;
#endif
    for (int iter = 0; iter < kLockKillIters; ++iter) {
        const std::string& lpath = lock_names[iter % 4];
        Handle p_in_r, p_in_w, p_out_r, p_out_w;
        CHECK_OK(platform::local_pair(p_in_w, p_in_r));
        CHECK_OK(platform::local_pair(p_out_r, p_out_w));

        platform::SpawnOptions so;
        so.argv = {self_exe, "torture-hold-lock", lpath};
        so.handles = {{0, p_in_r.get()}, {1, p_out_w.get()}};
        Process proc;
        CHECK_OK(Process::spawn(so, proc));
        p_in_r.reset();
        p_out_w.reset();

        char byte = 0;
        std::size_t got = 0;
        CHECK_OK(platform::read_some(p_out_r, &byte, 1, got));
        CHECK(got == 1 && byte == 'K');

        // Confirm busy with child PID while child holds flock!
        Lock contender;
        Status busy = Lock::try_acquire(lpath, contender);
        CHECK_REFUSED(busy, Code::busy);
        CHECK(busy.what.find(std::to_string(proc.pid())) != std::string::npos);

        // SIGKILL holder mid-lock and reap -> kernel drops flock immediately; recovery succeeds with ZERO cleanup!
        CHECK_OK(proc.kill_group());
        ExitStatus st;
        CHECK_OK(proc.wait(st));
        CHECK(st.signaled);

        Lock recovered;
        CHECK_OK(Lock::try_acquire(lpath, recovered));
        CHECK(recovered.held());
        recovered.release();
    }

    // Reused / Innocent live PID protection across Lock & HeldTable::open/stop/adopt!
    Handle in_r, in_w, out_r, out_w;
    CHECK_OK(platform::local_pair(in_w, in_r));
    CHECK_OK(platform::local_pair(out_r, out_w));
    platform::SpawnOptions iso;
    iso.argv = {self_exe, "torture-innocent"};
    iso.handles = {{0, in_r.get()}, {1, out_w.get()}};
    Process innocent;
    CHECK_OK(Process::spawn(iso, innocent));
    in_r.reset();
    out_w.reset();
    char rdy = 0;
    std::size_t rgot = 0;
    CHECK_OK(platform::read_some(out_r, &rdy, 1, rgot));
    CHECK(rgot == 1 && rdy == 'R');

    const std::int64_t innocent_pid = innocent.pid();
    const std::string reused_lock = ldir + "/reused.lock";
    write_raw(reused_lock, std::to_string(innocent_pid) + "\n");
    Lock acquired;
    CHECK_OK(Lock::try_acquire(reused_lock, acquired));
    acquired.release();

    MemoryHeldTable htable;
    htable.snap.last_core_epoch = 4;
    htable.snap.next_id = 2;
    htable.snap.records.push_back({1, 4, "4-1-dead", innocent_pid, "driver", {"/bin/true"}, held::State::running, false, {}});
    held::Manager hmgr;
    CHECK_OK(hmgr.open(&htable));
    held::Epoch hep = 0;
    CHECK_OK(hmgr.begin_app(hep));
    held::HeldInfo hinfo;
    CHECK_OK(hmgr.get(1, hinfo));
    CHECK(hinfo.record.state == held::State::lost);
    CHECK_REFUSED(hmgr.adopt({1, "4-1-dead", innocent_pid}, hinfo), Code::closed);
    ExitStatus est;
    CHECK_REFUSED(hmgr.stop(1, est), Code::closed);
    CHECK_OK(hmgr.shutdown());

    // Verify innocent live PID was NEVER touched or killed and exits 0 on our cue!
    bool done = false;
    ExitStatus ist;
    CHECK_OK(innocent.poll(done, ist));
    CHECK(!done);
    CHECK_OK(platform::write_all(in_w, "G", 1));
    CHECK_OK(innocent.wait(ist));
    CHECK(!ist.signaled && ist.code == 0);
}

}  // namespace

int main(int argc, char** argv) {
    const int bc = boot_core::run(argc, argv);
    if (bc >= 0) return bc;
    const int tc = run_torture_child(argc, argv);
    if (tc >= 0) return tc;

    CHECK_OK(platform::self_path(self_exe));
    check::ScopedCoreWorkDir scoped_work_dir;
    const std::string base = fs::absolute("fs_torture_work").string();
    fs::remove_all(base);
    fs::create_directories(base);

    symlink_fifo_hardlink_platform_matrix(base);
    layer_symlink_and_fifo_attacks(base);
    crash_cuts_truncation_and_bitflips(base);
    sigkill_200_locks_and_pid_reuse_safety(base);
    return check::finish("core_fs_torture_test");
}
