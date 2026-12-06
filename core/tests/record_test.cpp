// Unit tests of core layer 3 (core/record): schema round-trip, explicit envelope & checksums,
// additive evolution, lock contention, durable_replace_until crash recovery, state transitions,
// loud refusals, and plain `key value` core config parsing. No real time, no sockets.
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4305)
#endif
#include "CoreRecordNextTable.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#include "check.h"
#include "platform/internal.h"
#include "record/record.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif

using namespace nexus::core;
using platform::Code;
using platform::Status;
namespace fs = std::filesystem;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

std::string read_raw(const std::string& path) {
    std::string out;
    platform::read_file(path, 1 << 24, out);
    return out;
}

void write_raw(const std::string& path, const std::string& bytes) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

bool same_build(const record::BuildInfo& a, const record::BuildInfo& b) {
    return a.id == b.id && a.path == b.path && a.iface_major == b.iface_major && a.iface_minor == b.iface_minor &&
           a.store_version == b.store_version && a.min_store_version == b.min_store_version;
}

bool same_record(const record::CoreRecord& a, const record::CoreRecord& b) {
    if (!same_build(a.last_good, b.last_good) || a.shun.size() != b.shun.size() ||
        a.probation.active != b.probation.active || !same_build(a.probation.candidate, b.probation.candidate) ||
        a.probation.started_at_ms != b.probation.started_at_ms || a.probation.deadline_ms != b.probation.deadline_ms ||
        a.probation.previous_last_good != b.probation.previous_last_good ||
        a.held_processes.size() != b.held_processes.size() || a.has_handover != b.has_handover ||
        a.handover != b.handover) {
        return false;
    }
    for (std::size_t i = 0; i < a.shun.size(); ++i) {
        if (a.shun[i].id != b.shun[i].id || a.shun[i].reason != b.shun[i].reason ||
            a.shun[i].at_ms != b.shun[i].at_ms || a.shun[i].count != b.shun[i].count) return false;
    }
    for (std::size_t i = 0; i < a.held_processes.size(); ++i) {
        const auto& x = a.held_processes[i], & y = b.held_processes[i];
        if (x.id != y.id || x.kind != y.kind || x.tag != y.tag || x.pid != y.pid ||
            x.start_token != y.start_token || x.generation != y.generation || x.metadata != y.metadata) return false;
    }
    return true;
}

record::CoreRecord sample_record() {
    record::CoreRecord rec;
    rec.last_good = {"app-good-1", "apps/app-good-1", 2, 1, 14, 10};
    rec.shun = {{"app-bad-1", "crashed on start", 1700000100, 2}, {"app-bad-2", "missed heartbeat", 1700000200, 1}};
    rec.probation = {true, {"app-cand-3", "apps/app-cand-3", 2, 2, 15, 10}, 1700000300, 1700120300, "app-good-1"};
    rec.held_processes = {
        {"ai-emma", "ai", "emma", 4242, 99887766, 3, {0x00, 0x01, 0xfe, 0xff, 'o', 'k'}},
        {"pty-1", "pty", "rescue", 5151, 11223344, 4, {}},
    };
    rec.has_handover = true;
    rec.handover = {0xde, 0xad, 0x00, 0xbe, 0xef, 0x42};
    return rec;
}

void roundtrip_and_missing(const std::string& root) {
    phase("roundtrip_and_missing");
    record::CoreRecord missing_rec;
    missing_rec.last_good.id = "keep-untouched";
    record::LoadInfo info;
    CHECK_REFUSED(record::load(root + "/no-such-dir", missing_rec, &info, false), Code::not_found);
    CHECK(missing_rec.last_good.id == "keep-untouched");
    CHECK_REFUSED(record::load(root + "/no-such-dir", missing_rec, &info, true), Code::not_found);
    CHECK(missing_rec.last_good.id == "keep-untouched" && !fs::exists(root + "/no-such-dir"));

    const std::string file_root = root + "-notdir";
    write_raw(file_root, "x");
    CHECK(!record::load(file_root, missing_rec, &info, true).ok());
    CHECK(missing_rec.last_good.id == "keep-untouched");
    fs::remove(file_root);

    fs::create_directories(root);
    CHECK_REFUSED(record::load(root, missing_rec, &info, false), Code::not_found);
    CHECK_OK(record::load(root, missing_rec, &info, true));
    CHECK(!info.found && missing_rec.shun.empty());

    const record::CoreRecord rec = sample_record();
    std::string wire_bytes;
    CHECK_OK(record::encode(rec, wire_bytes));
    CHECK(wire_bytes.size() > 16 && wire_bytes.substr(0, 4) == "NXCR");

    record::CoreRecord decoded;
    record::LoadInfo dec_info;
    CHECK_OK(record::decode(wire_bytes, decoded, &dec_info));
    CHECK(dec_info.found && dec_info.major == record::format_major && dec_info.minor == record::format_minor &&
          dec_info.unknown_fields == 0);
    CHECK(same_record(rec, decoded));

    // Empty 0-byte handover with has_handover=true stays distinct from has_handover=false.
    record::CoreRecord zero_ho;
    CHECK_OK(record::set_handover(zero_ho, {}));
    CHECK_OK(record::save(root, zero_ho));
    record::CoreRecord loaded;
    CHECK_OK(record::load(root, loaded, &dec_info));
    CHECK(dec_info.found && loaded.has_handover && loaded.handover.empty());

    CHECK_OK(record::save(root, rec));
    CHECK_OK(record::load(root, loaded, &dec_info));
    CHECK(dec_info.found && same_record(rec, loaded));
}

void corruption_and_versions(const std::string& root) {
    phase("corruption_and_versions");
    const record::CoreRecord rec = sample_record();
    std::string good_bytes;
    CHECK_OK(record::encode(rec, good_bytes));

    // Truncated at every prefix length.
    record::CoreRecord out = rec;
    for (std::size_t n = 0; n < good_bytes.size(); ++n) {
        CHECK_REFUSED(record::decode(good_bytes.substr(0, n), out), Code::invalid);
        CHECK(same_record(out, rec));
    }

    // Trailing byte.
    CHECK_REFUSED(record::decode(good_bytes + '\0', out), Code::invalid);

    // Bad magic.
    std::string bad_magic = good_bytes;
    bad_magic[0] = 'X';
    CHECK_REFUSED(record::decode(bad_magic, out), Code::invalid);

    // Every byte flipped -> refused loudly (magic, header CRC, or payload CRC).
    for (std::size_t i = 0; i < good_bytes.size(); ++i) {
        for (std::uint8_t mask : {std::uint8_t(0x01), std::uint8_t(0x80), std::uint8_t(0xff)}) {
            std::string flipped = good_bytes;
            flipped[i] = static_cast<char>(static_cast<std::uint8_t>(flipped[i]) ^ mask);
            Status s = record::decode(flipped, out);
            CHECK(!s.ok() && s.code == Code::invalid && !s.what.empty());
        }
    }

    // Incompatible major version with valid header CRC.
    std::string bad_major = good_bytes;
    bad_major[4] = 2;
    bad_major[5] = 0;
    const std::uint32_t hcrc = nexuscorerecordnext::schema_crc32c(reinterpret_cast<const std::uint8_t*>(bad_major.data()), 12);
    nexuscorerecordnext::TableFixedPut32(reinterpret_cast<std::uint8_t*>(bad_major.data()) + 12, hcrc);
    Status maj_status = record::decode(bad_major, out);
    CHECK_REFUSED(maj_status, Code::invalid);
    CHECK(maj_status.what.find("major version 2") != std::string::npos);

    // Corrupt, truncated, or unsupported-major file on disk must be refused by load(), update(), and normal save().
    const std::string cdir = root + "-corrupt";
    fs::create_directories(cdir);
    std::string damaged = good_bytes;
    damaged[damaged.size() - 1] ^= 0x55;
    write_raw(cdir + "/record", damaged);
    CHECK_REFUSED(record::load(cdir, out, nullptr, true), Code::invalid);
    CHECK_REFUSED(record::update(cdir, [](record::CoreRecord& r) { r.last_good.id = "clobber"; return Status{}; }),
                  Code::invalid);
    CHECK_REFUSED(record::save(cdir, rec), Code::invalid);
    CHECK(read_raw(cdir + "/record") == damaged);

    const std::string trunc = good_bytes.substr(0, 10);
    write_raw(cdir + "/record", trunc);
    CHECK_REFUSED(record::save(cdir, rec), Code::invalid);
    CHECK(read_raw(cdir + "/record") == trunc);

    write_raw(cdir + "/record", bad_major);
    Status save_maj = record::save(cdir, rec);
    CHECK_REFUSED(save_maj, Code::invalid);
    CHECK(save_maj.what.find("major version 2") != std::string::npos);
    CHECK(read_raw(cdir + "/record") == bad_major);

    // Non-regular/unreadable existing path (<root>/record is a directory) propagates read error on normal save().
    const std::string iodir = root + "-io";
    fs::create_directories(iodir + "/record");
    CHECK(!record::save(iodir, rec).ok());
    CHECK(fs::is_directory(iodir + "/record"));

    // Explicit recovery overwrite replaces damaged and bad-major records cleanly.
    record::SaveOptions rec_opts;
    rec_opts.allow_corrupt_overwrite = true;
    CHECK_OK(record::save(cdir, rec, rec_opts));
    record::CoreRecord recovered;
    CHECK_OK(record::load(cdir, recovered));
    CHECK(same_record(rec, recovered));

    write_raw(cdir + "/record", damaged);
    CHECK_OK(record::save(cdir, rec, rec_opts));
    CHECK_OK(record::load(cdir, recovered));
    CHECK(same_record(rec, recovered));
}

void additive_evolution(const std::string& root) {
    phase("additive_evolution");
    namespace next = nexuscorerecordnext;
    next::CoreRecordBuilder b;
    auto* r = b.GetRoot();
    CHECK(r != nullptr);
    auto put_s = [&](next::TableRef& slot, const std::string& s) {
        next::TableStringEmplace(b.main, slot, s.data(), static_cast<std::int64_t>(s.size()));
    };
    put_s(r->last_good.id, "app-2");
    put_s(r->last_good.path, "apps/app-2");
    put_s(r->last_good.note, "newer-build-note");
    r->last_good.iface_major = 3;
    r->last_good.iface_minor = 4;
    r->last_good.store_version = 20;
    r->last_good.min_store_version = 10;

    auto* sh = next::CoreRecordShunAdd(b.main, r->shun);
    put_s(sh->id, "app-1");
    put_s(sh->reason, "oom");
    sh->at_ms = 999;
    sh->count = 3;
    sh->exit_code = 137;

    r->probation.active = true;
    put_s(r->probation.candidate.id, "app-3");
    r->probation.started_at_ms = 1000;
    r->probation.deadline_ms = 2000;
    put_s(r->probation.previous_last_good, "app-2");
    r->probation.restart_count = 1;

    auto* hp = next::CoreRecordHeldProcessesAdd(b.main, r->held_processes);
    put_s(hp->id, "pty-9");
    put_s(hp->kind, "pty");
    hp->pid = 777;
    hp->restarts = 2;

    r->has_handover = true;
    auto* hb = next::TableBytesEmplace(b.main, r->handover, 3);
    hb[0] = 7; hb[1] = 8; hb[2] = 9;
    r->epoch = 42;
    put_s(r->extra_label, "canary");

    CHECK(b.Lock());
    const std::int64_t n = next::CoreRecordMeasure(b);
    CHECK(n > 0);
    std::string newer_env(16 + static_cast<std::size_t>(n), '\0');
    auto* p = reinterpret_cast<std::uint8_t*>(newer_env.data());
    std::memcpy(p, "NXCR", 4);
    p[4] = 1; p[5] = 0;  // compatible major=1
    p[6] = 1; p[7] = 0;  // newer minor=1
    next::TableFixedPut32(p + 8, static_cast<std::uint32_t>(n));
    next::TableFixedPut32(p + 12, next::schema_crc32c(p, 12));
    CHECK(next::CoreRecordSave(b, p + 16, n) == n);

    const std::string edir = root + "-evolve";
    fs::create_directories(edir);
    write_raw(edir + "/record", newer_env);
    record::CoreRecord old_reads;
    record::LoadInfo info;
    CHECK_OK(record::load(edir, old_reads, &info));
    CHECK(info.found && info.major == 1 && info.minor == 1 && info.unknown_fields >= 5 && info.newer_minor);
    CHECK(old_reads.last_good.id == "app-2" && old_reads.last_good.iface_major == 3 &&
          old_reads.shun.size() == 1 && old_reads.shun[0].id == "app-1" &&
          old_reads.probation.active && old_reads.probation.candidate.id == "app-3" &&
          old_reads.held_processes.size() == 1 && old_reads.held_processes[0].pid == 777 &&
          old_reads.has_handover && old_reads.handover == (std::vector<std::uint8_t>{7, 8, 9}));

    // Stella probe / [H-03]: no-op v1.0 update() or save() MUST refuse to strip newer-minor v1.1 fields by default.
    CHECK_REFUSED(record::update(edir, [](record::CoreRecord&) { return Status{}; }), Code::invalid);
    CHECK_REFUSED(record::save(edir, old_reads), Code::invalid);
    record::SaveOptions corrupt_only;
    corrupt_only.allow_corrupt_overwrite = true;
    CHECK_REFUSED(record::save(edir, old_reads, corrupt_only), Code::invalid);
    const std::string after_refused = read_raw(edir + "/record");
    CHECK(after_refused == newer_env);
    {
        const std::int64_t rneed = next::CoreRecordLoadMeasure(
            reinterpret_cast<const std::uint8_t*>(after_refused.data()) + 16, static_cast<std::int64_t>(after_refused.size() - 16));
        CHECK(rneed > 0);
        std::vector<std::uint8_t> rreg(static_cast<std::size_t>(rneed), 0);
        next::TableReport rrep;
        const next::CoreRecord* v11 = next::CoreRecordLoad(
            rreg.data(), rneed, reinterpret_cast<const std::uint8_t*>(after_refused.data()) + 16,
            static_cast<std::int64_t>(after_refused.size() - 16), &rrep);
        CHECK(v11 != nullptr && !rrep.damaged && v11->epoch == 42 &&
              next::TableStringAt(v11->extra_label).length == 6 && v11->probation.restart_count == 1 &&
              v11->shun.size() == 1 && v11->shun[0].exit_code == 137 &&
              v11->held_processes.size() == 1 && v11->held_processes[0].restarts == 2);
    }
    record::WriteOptions force_down;
    force_down.allow_minor_downgrade = true;
    CHECK_OK(record::update(edir, [](record::CoreRecord&) { return Status{}; }, force_down));
    CHECK_OK(record::load(edir, old_reads, &info));
    CHECK(info.minor == 0 && !info.newer_minor && info.unknown_fields == 0 && old_reads.last_good.id == "app-2");

    // Older record (minor 0) read cleanly by newer schema.
    std::string old_env;
    CHECK_OK(record::encode(sample_record(), old_env));
    const std::int64_t need = next::CoreRecordLoadMeasure(
        reinterpret_cast<const std::uint8_t*>(old_env.data()) + 16, static_cast<std::int64_t>(old_env.size() - 16));
    CHECK(need > 0);
    std::vector<std::uint8_t> reg(static_cast<std::size_t>(need), 0);
    next::TableReport rep;
    const next::CoreRecord* nr = next::CoreRecordLoad(
        reg.data(), need, reinterpret_cast<const std::uint8_t*>(old_env.data()) + 16,
        static_cast<std::int64_t>(old_env.size() - 16), &rep);
    CHECK(nr != nullptr && !rep.damaged && !rep.refused && rep.unknown == 0 && nr->epoch == 0);
}

void lock_and_crash_recovery(const std::string& root) {
    phase("lock_and_crash_recovery");
    const std::string dir = root + "-crash";
    fs::create_directories(dir);
    record::CoreRecord v1;
    CHECK_OK(record::set_last_good(v1, {"v1", "apps/v1", 1, 0, 1, 1}));
    CHECK_OK(record::upsert_held(v1, {"ai-1", "ai", "emma", 101, 202, 1, {1, 2}}));
    CHECK_OK(record::shun_build(v1, "v0", "bad", 10));

    record::CoreRecord v2 = v1;
    CHECK_OK(record::begin_probation(v2, {"v2", "apps/v2", 1, 0, 2, 1}, 50, 1050));

    for (int step = platform::internal::open_temp; step <= platform::internal::sync_dir; ++step) {
        CHECK_OK(record::save(dir, v1));
        std::vector<int> taken;
        record::WriteOptions opts;
        opts.stop_after_step = step;
        opts.step_seen = [](int st, void* ctx) { static_cast<std::vector<int>*>(ctx)->push_back(st); };
        opts.step_context = &taken;
        Status s = record::save(dir, v2, opts);
        CHECK(!s.ok() && s.what.find("stopped after step " + std::to_string(step)) != std::string::npos);
        CHECK(static_cast<int>(taken.size()) == step);
        record::CoreRecord on_disk;
        CHECK_OK(record::load(dir, on_disk));
        CHECK(same_record(on_disk, step >= platform::internal::rename_temp ? v2 : v1));
        CHECK(fs::exists(platform::internal::temp_path(dir + "/record")) == (step < platform::internal::rename_temp));
    }

    // Lock contention refuses load, save, and update immediately with Code::busy.
    platform::Lock other;
    CHECK_OK(platform::Lock::try_acquire(dir + "/record.lock", other));
    record::CoreRecord dummy;
    CHECK_REFUSED(record::load(dir, dummy), Code::busy);
    CHECK_REFUSED(record::load(dir, dummy, nullptr, true), Code::busy);
    CHECK_REFUSED(record::save(dir, v1), Code::busy);
    CHECK_REFUSED(record::update(dir, [](record::CoreRecord&) { return Status{}; }), Code::busy);
    other.release();
    CHECK_OK(record::load(dir, dummy));

    // Brief lock contention in concurrent reader retries cleanly instead of spurious single-shot LOCK_NB failure.
    std::atomic<bool> holder_locked{false};
    std::thread holder([&]() {
        platform::Lock hl;
        if (!platform::Lock::try_acquire(dir + "/record.lock", hl).ok()) return;
        holder_locked.store(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(18));
        hl.release();
    });
    while (!holder_locked.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    record::CoreRecord concurrent;
    CHECK_OK(record::load(dir, concurrent));
    CHECK(same_record(concurrent, v2));
    holder.join();
}

void transitions_and_refusals(const std::string& root) {
    phase("transitions_and_refusals");
    const std::string dir = root + "-trans";
    fs::create_directories(dir);

    // Empty root refused.
    record::CoreRecord tmp;
    CHECK_REFUSED(record::load("", tmp), Code::invalid);
    CHECK_REFUSED(record::save("", tmp), Code::invalid);
    CHECK_REFUSED(record::update("", [](record::CoreRecord&) { return Status{}; }), Code::invalid);

    // Probation commit & rollback preserving held_processes & handover.
    CHECK_OK(record::update(dir, [](record::CoreRecord& r) {
        Status s = record::set_last_good(r, {"b1", "apps/b1", 1, 0, 1, 1});
        if (!s.ok()) return s;
        s = record::upsert_held(r, {"h1", "ai", "rowan", 111, 222, 1, {9}});
        return s.ok() ? record::set_handover(r, {4, 5, 6}) : s;
    }));
    CHECK_OK(record::update(dir, [](record::CoreRecord& r) {
        return record::begin_probation(r, {"b2", "apps/b2", 1, 1, 2, 1}, 100, 120100);
    }));
    CHECK_OK(record::update(dir, [](record::CoreRecord& r) { return record::rollback_probation(r, "hung", 500); }));
    record::CoreRecord r;
    CHECK_OK(record::load(dir, r));
    CHECK(r.last_good.id == "b1" && !r.probation.active && record::is_shunned(r, "b2") &&
          r.shun.size() == 1 && r.shun[0].count == 1 && r.held_processes.size() == 1 && r.held_processes[0].id == "h1");

    // Cannot start probation on shunned b2 until unshunned; cannot shun b1.
    CHECK_REFUSED(record::begin_probation(r, {"b2", "", 1, 1, 2, 1}, 600, 1000), Code::invalid);
    CHECK_REFUSED(record::shun_build(r, "b1", "no", 600), Code::invalid);
    CHECK_REFUSED(record::set_last_good(r, {"b2", "", 1, 1, 2, 1}), Code::invalid);
    CHECK_REFUSED(record::unshun_build(r, "missing"), Code::not_found);
    CHECK_OK(record::unshun_build(r, "b2"));
    CHECK_OK(record::begin_probation(r, {"b2", "apps/b2", 1, 1, 2, 1}, 600, 1000));
    CHECK_REFUSED(record::begin_probation(r, {"b3", "", 1, 1, 2, 1}, 700, 1000), Code::invalid);
    CHECK_REFUSED(record::shun_build(r, "b2", "active", 700), Code::invalid);
    CHECK_OK(record::commit_probation(r));
    CHECK(r.last_good.id == "b2" && !r.probation.active && r.held_processes.size() == 1);

    std::vector<std::uint8_t> ho;
    CHECK(record::take_handover(r, ho) && ho == (std::vector<std::uint8_t>{4, 5, 6}));
    CHECK(!record::take_handover(r, ho) && ho.empty());

    // Held upsert/remove and oversize handover refusal.
    CHECK_OK(record::upsert_held(r, {"h1", "ai", "rowan", 112, 223, 2, {10}}));
    CHECK(r.held_processes.size() == 1 && r.held_processes[0].pid == 112);
    CHECK_OK(record::remove_held(r, "h1"));
    CHECK_REFUSED(record::remove_held(r, "h1"), Code::not_found);
    std::vector<std::uint8_t> huge(record::max_handover_bytes + 1, 0xaa);
    CHECK_REFUSED(record::set_handover(r, huge), Code::too_long);
    CHECK_REFUSED(record::set_last_good(r, {std::string("a\0b", 3), "", 1, 0, 1, 1}), Code::invalid);
    CHECK_REFUSED(record::begin_probation_for(r, {"b3", "apps/b3", 1, 1, 3, 1}, std::numeric_limits<std::int64_t>::max() - 10, 100), Code::invalid);
    CHECK_REFUSED(record::begin_probation_for(r, {"b3", "apps/b3", 1, 1, 3, 1}, -1, 100), Code::invalid);
    CHECK_REFUSED(record::begin_probation_for(r, {"b3", "apps/b3", 1, 1, 3, 1}, 100, -1), Code::invalid);
    CHECK_OK(record::begin_probation_for(r, {"b3", "apps/b3", 1, 1, 3, 1}, 1000, record::max_config_duration_ms));
    CHECK(r.probation.active && r.probation.deadline_ms == 1000 + record::max_config_duration_ms);
}

void config_reader(const std::string& root) {
    phase("config_reader");
    const std::string dir = root + "-cfg";
    fs::create_directories(dir);
    record::Config cfg;
    CHECK_OK(record::load_config(dir, cfg));
    CHECK(!cfg.found && cfg.first_start_deadline_ms == 60000 && cfg.first_start_poll_ms == 100 &&
          cfg.probation_ms == 120000 && cfg.rescue_cli_path.empty());

    write_raw(dir + "/config",
              "# core configuration\r\n"
              "\tfirst_start_deadline_ms 45000\r\n"
              "first_start_poll_ms\t250\n"
              "probation_ms 180000  \n"
              "rescue_cli_path /Applications/Claude Code/claude\n"
              "future_option enabled\n");
    CHECK_OK(record::load_config(dir, cfg));
    CHECK(cfg.found && cfg.first_start_deadline_ms == 45000 && cfg.first_start_poll_ms == 250 &&
          cfg.probation_ms == 180000 && cfg.rescue_cli_path == "/Applications/Claude Code/claude" &&
          cfg.unknown_keys == 1);

    // Windows drive path accepted cleanly by parse_config.
    CHECK_OK(record::parse_config("rescue_cli_path C:\\Program Files\\claude.exe\n", "win", cfg));
    CHECK(cfg.rescue_cli_path == "C:\\Program Files\\claude.exe");

    // Refusals.
    CHECK_REFUSED(record::parse_config("probation_ms\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("probation_ms   \n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("probation_ms 1\nprobation_ms 2\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("probation_ms 0\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("probation_ms -5\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("probation_ms 10ms\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("first_start_deadline_ms 100\nfirst_start_poll_ms 101\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("rescue_cli_path relative/claude\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config(std::string("probation_ms 10\0x\n", 18), "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config(std::string(record::max_config_bytes + 1, ' '), "t", cfg), Code::too_long);
    CHECK_REFUSED(record::parse_config("probation_ms 9223372036854775807\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("first_start_deadline_ms 86400001\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("first_start_poll_ms 86400001\n", "t", cfg), Code::invalid);
    CHECK_OK(record::parse_config("first_start_deadline_ms 86400000\nfirst_start_poll_ms 86400000\nprobation_ms 86400000\n", "t", cfg));
    CHECK(cfg.probation_ms == record::max_config_duration_ms);
    CHECK_REFUSED(record::load_config("", cfg), Code::invalid);
}

struct FailingAllocState {
    int fail_at = 0;
    int count = 0;
};

void* failing_alloc(void* ctx, std::int64_t bytes) {
    auto* st = static_cast<FailingAllocState*>(ctx);
    ++st->count;
    if (st->fail_at > 0 && st->count == st->fail_at) return nullptr;
    return bytes > 0 ? std::calloc(1, static_cast<std::size_t>(bytes)) : nullptr;
}

void failing_free(void*, void* ptr) { std::free(ptr); }

void arena_oom_and_max_handover(const std::string& root) {
    phase("arena_oom_and_max_handover");
    record::CoreRecord big = sample_record();
    big.held_processes[0].metadata.assign(128u << 10, 0x5a);
    big.handover.assign(128u << 10, 0xa5);

    FailingAllocState probe;
    std::string ok_wire;
    CHECK_OK(record::internal::encode_with(big, failing_alloc, failing_free, &probe, ok_wire));
    CHECK(probe.count >= 2 && !ok_wire.empty());

    // Fail at every single segment/span/pack allocation step: must refuse with Code::too_long and never emit partial CRC data.
    for (int f = 1; f <= probe.count; ++f) {
        FailingAllocState st{f, 0};
        std::string out = "untouched";
        Status s = record::internal::encode_with(big, failing_alloc, failing_free, &st, out);
        CHECK(!s.ok() && (s.code == Code::too_long || s.code == Code::invalid));
        CHECK(out == "untouched");
    }

    // Exact max_handover_bytes (4 MiB) + populated metadata round-trip, and max+1 refusal before touching disk.
    const std::string mdir = root + "-maxho";
    fs::create_directories(mdir);
    record::CoreRecord max_rec = sample_record();
    max_rec.has_handover = true;
    max_rec.handover.resize(record::max_handover_bytes);
    for (std::size_t i = 0; i < max_rec.handover.size(); ++i) {
        max_rec.handover[i] = static_cast<std::uint8_t>((i * 131u + 7u) & 0xffu);
    }
    CHECK_OK(record::save(mdir, max_rec));
    record::CoreRecord loaded_max;
    record::LoadInfo minfo;
    CHECK_OK(record::load(mdir, loaded_max, &minfo));
    CHECK(minfo.found && same_record(max_rec, loaded_max));

    const std::string disk_before = read_raw(mdir + "/record");
    record::CoreRecord over_ho = max_rec;
    over_ho.handover.push_back(0x99);
    CHECK_REFUSED(record::save(mdir, over_ho), Code::too_long);
    CHECK(read_raw(mdir + "/record") == disk_before);

    // Multiple max-sized held metadata blobs exceeding max_record_bytes also fail cleanly before touching disk.
    record::CoreRecord over_rec = max_rec;
    for (int i = 0; i < 4; ++i) {
        over_rec.held_processes.push_back({"extra-" + std::to_string(i), "ai", "t", 1, 2, 3, max_rec.handover});
    }
    CHECK_REFUSED(record::save(mdir, over_rec), Code::too_long);
    CHECK(read_raw(mdir + "/record") == disk_before);
}

}  // namespace

int main() {
    const std::string root = fs::absolute("record-root").string();
    fs::remove_all(root);
    fs::remove_all(root + "-corrupt");
    fs::remove_all(root + "-io");
    fs::remove_all(root + "-evolve");
    fs::remove_all(root + "-crash");
    fs::remove_all(root + "-trans");
    fs::remove_all(root + "-cfg");
    fs::remove_all(root + "-maxho");
    fs::remove(root + "-notdir");
    roundtrip_and_missing(root);
    corruption_and_versions(root);
    additive_evolution(root);
    lock_and_crash_recovery(root);
    transitions_and_refusals(root);
    config_reader(root);
    arena_oom_and_max_handover(root);
    return check::finish("core_record_test");
}
