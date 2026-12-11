// Unit tests of core layer 3 (core/record): schema round-trip, explicit envelope & checksums,
// additive evolution, lock contention, durable_replace_until crash recovery, state transitions,
// loud refusals, and plain `key value` core config parsing. No real time, no sockets.
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4305)
#endif
#include "CoreRecordNextTable.h"
#include "CoreRecordTable.h"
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
    if (!platform::read_file(path, 1 << 24, out).ok()) out.clear();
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
    if (!same_build(a.last_good, b.last_good) || a.good_ring.size() != b.good_ring.size() ||
        a.rescue_build != b.rescue_build || a.rescue_reason != b.rescue_reason ||
        a.next_frame_seq != b.next_frame_seq || a.shun.size() != b.shun.size() ||
        a.probation.active != b.probation.active || !same_build(a.probation.candidate, b.probation.candidate) ||
        a.probation.started_at_ms != b.probation.started_at_ms || a.probation.deadline_ms != b.probation.deadline_ms ||
        a.probation.previous_last_good != b.probation.previous_last_good ||
        a.held_processes.size() != b.held_processes.size() || a.has_handover != b.has_handover ||
        a.handover != b.handover) {
        return false;
    }
    for (std::size_t i = 0; i < a.good_ring.size(); ++i) {
        if (!same_build(a.good_ring[i], b.good_ring[i])) return false;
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
    rec.good_ring = {rec.last_good};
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
    CHECK_OK(record::load(root + "/no-such-dir", missing_rec, &info, true));
    CHECK(!info.found && missing_rec.last_good.id.empty() && !fs::exists(root + "/no-such-dir"));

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

    // Explicit allow_corrupt_overwrite replaces damaged and bad-major legacy records cleanly.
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
    CHECK(info.found && info.major == 1 && info.minor == 1 && info.unknown_fields >= 5);
    CHECK(old_reads.last_good.id == "app-2" && old_reads.last_good.iface_major == 3 &&
          old_reads.shun.size() == 1 && old_reads.shun[0].id == "app-1" &&
          old_reads.probation.active && old_reads.probation.candidate.id == "app-3" &&
          old_reads.held_processes.size() == 1 && old_reads.held_processes[0].pid == 777 &&
          old_reads.has_handover && old_reads.handover == (std::vector<std::uint8_t>{7, 8, 9}));

    // Both update() and save() (even with allow_corrupt_overwrite) refuse to downgrade newer-minor 1.1 unless allowed.
    CHECK(info.newer_minor);
    CHECK_REFUSED(record::update(edir, [](record::CoreRecord&) { return Status{}; }), Code::invalid);
    CHECK_REFUSED(record::save(edir, old_reads), Code::invalid);
    record::SaveOptions corrupt_only;
    corrupt_only.allow_corrupt_overwrite = true;
    CHECK_REFUSED(record::save(edir, old_reads, corrupt_only), Code::invalid);
    CHECK(read_raw(edir + "/record") == newer_env);
    {
        record::SaveOptions allow_dg;
        allow_dg.allow_minor_downgrade = true;
        CHECK_OK(record::save(edir, old_reads, allow_dg));
        record::LoadInfo after_dg;
        record::CoreRecord reloaded;
        CHECK_OK(record::load(edir, reloaded, &after_dg));
        CHECK(!after_dg.newer_minor && after_dg.minor == 0 && after_dg.unknown_fields == 0);
    }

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
    // core.md M3: validate() and mutators must refuse records whose aggregate encoded slot frame exceeds slot capacity
    // even when each individual field is under max_handover_bytes (2 MiB).
    record::CoreRecord big;
    std::vector<std::uint8_t> chunk(std::size_t(1600) << 10, 0x55);
    CHECK_OK(record::upsert_held(big, {"h1", "ai", "w1", 10, 11, 1, chunk}));
    // Second 1.6 MiB held metadata would push total past default_slot_bytes (3 MiB): refused atomically.
    CHECK_REFUSED(record::upsert_held(big, {"h2", "ai", "w2", 12, 13, 1, chunk}), Code::too_long);
    CHECK(big.held_processes.size() == 1);
    // Handover of 1.6 MiB on top of 1.6 MiB held metadata is also refused atomically.
    CHECK_REFUSED(record::set_handover(big, chunk), Code::too_long);
    CHECK(!big.has_handover);
    // Direct construction exceeding default_slot_bytes fails validate().
    big.held_processes.push_back({"h2", "ai", "w2", 12, 13, 1, chunk});
    CHECK_REFUSED(record::validate(big), Code::too_long);
    big.held_processes.pop_back();
    // Custom smaller slot capacity enforced by validate_for_slot().
    CHECK_OK(record::validate_for_slot(big, record::default_slot_bytes));
    CHECK_REFUSED(record::validate_for_slot(big, 8192), Code::too_long);
}

void config_reader(const std::string& root) {
    phase("config_reader");
    const std::string dir = root + "-cfg";
    fs::create_directories(dir);
    record::Config cfg;
    CHECK_OK(record::load_config(dir, cfg));
    CHECK(!cfg.found && cfg.first_start_deadline_ms == 60000 && cfg.first_start_poll_ms == 100 &&
          cfg.probation_ms == 120000 && cfg.ballast_bytes == record::default_ballast_bytes &&
          cfg.slot_bytes == record::default_slot_bytes);

    write_raw(dir + "/config",
              "# core configuration\r\n"
              "\tfirst_start_deadline_ms 45000\r\n"
              "first_start_poll_ms\t250\n"
              "probation_ms 180000  \n"
              "ballast_bytes 1048576\n"
              "slot_bytes 65536\n"
              "rescue_cli_path /Applications/Claude Code/claude\n"
              "future_option enabled\n");
    CHECK_OK(record::load_config(dir, cfg));
    CHECK(cfg.found && cfg.first_start_deadline_ms == 45000 && cfg.first_start_poll_ms == 250 &&
          cfg.probation_ms == 180000 && cfg.ballast_bytes == 1048576 && cfg.slot_bytes == 65536 &&
          cfg.unknown_keys == 2);

    // Refusals.
    CHECK_REFUSED(record::parse_config("probation_ms\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("probation_ms   \n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("probation_ms 1\nprobation_ms 2\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("probation_ms 0\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("probation_ms -5\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("probation_ms 10ms\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("first_start_deadline_ms 100\nfirst_start_poll_ms 101\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("slot_bytes 100\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config("ballast_bytes -1\n", "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config(std::string("probation_ms 10\0x\n", 18), "t", cfg), Code::invalid);
    CHECK_REFUSED(record::parse_config(std::string(record::max_config_bytes + 1, ' '), "t", cfg), Code::too_long);
    CHECK_REFUSED(record::load_config("", cfg), Code::invalid);
}

void good_ring_and_ping_pong_slots(const std::string& root) {
    phase("good_ring_and_ping_pong_slots");
    const std::string dir = root + "-slots";
    fs::remove_all(dir);

    // 3-deep good_ring promotion, dedup, step_back, and validation refusals.
    record::CoreRecord rec;
    CHECK_OK(record::set_last_good(rec, {"b1", "apps/b1", 1, 0, 1, 1}));
    for (const char* id : {"b2", "b3", "b4"}) {
        CHECK_OK(record::begin_probation(rec, {id, std::string("apps/") + id, 1, 0, 1, 1}, 100, 200));
        CHECK_OK(record::commit_probation(rec));
    }
    CHECK(rec.good_ring.size() == 3 && rec.last_good.id == "b4" &&
          rec.good_ring[0].id == "b4" && rec.good_ring[1].id == "b3" && rec.good_ring[2].id == "b2");
    // Re-promoting b2 moves it to front without duplicating.
    CHECK_OK(record::begin_probation(rec, {"b2", "apps/b2", 1, 0, 1, 1}, 300, 400));
    CHECK_OK(record::commit_probation(rec));
    CHECK(rec.good_ring.size() == 3 && rec.good_ring[0].id == "b2" &&
          rec.good_ring[1].id == "b4" && rec.good_ring[2].id == "b3");

    // Step back b2 -> b4 -> b3 -> empty.
    CHECK_OK(record::step_back_good_ring(rec, "crash-loop b2", 500));
    CHECK(rec.last_good.id == "b4" && rec.good_ring.size() == 2 && record::is_shunned(rec, "b2"));
    CHECK_OK(record::step_back_good_ring(rec, "crash-loop b4", 600));
    CHECK(rec.last_good.id == "b3" && rec.good_ring.size() == 1 && record::is_shunned(rec, "b4"));
    CHECK_OK(record::step_back_good_ring(rec, "crash-loop b3", 700));
    CHECK(rec.last_good.id.empty() && rec.good_ring.empty() && record::is_shunned(rec, "b3"));
    CHECK_REFUSED(record::step_back_good_ring(rec, "none", 800), Code::not_found);

    // Pre-allocated ping-pong slots + ballast.
    CHECK_OK(record::init_survival_storage(dir, {16384, 8192}));
    record::StorageStatus st{};
    CHECK_OK(record::inspect_storage(dir, st));
    CHECK(st.slots_present && st.ballast_present && st.ballast_size == 16384 && st.generation == 0);

    record::CoreRecord s1;
    CHECK_OK(record::set_last_good(s1, {"g1", "apps/g1", 1, 0, 1, 1}));
    CHECK_OK(record::save(dir, s1));
    record::LoadInfo linfo;
    record::CoreRecord loaded;
    CHECK_OK(record::load(dir, loaded, &linfo));
    CHECK(linfo.found && linfo.slot_generation == 1 && linfo.active_slot == 1 && loaded.last_good.id == "g1");

    record::CoreRecord s2 = s1;
    CHECK_OK(record::begin_probation(s2, {"g2", "apps/g2", 1, 0, 1, 1}, 10, 20));
    CHECK_OK(record::commit_probation(s2));
    CHECK_OK(record::save(dir, s2));
    CHECK_OK(record::load(dir, loaded, &linfo));
    CHECK(linfo.slot_generation == 2 && linfo.active_slot == 2 && loaded.good_ring.size() == 2 && loaded.last_good.id == "g2");

    // Corrupting slot.b (gen=2) leaves intact slot.a (gen=1) readable!
    std::string raw_b = read_raw(dir + "/record.slot.b");
    raw_b[33] ^= 0xff;
    write_raw(dir + "/record.slot.b", raw_b);
    CHECK_OK(record::load(dir, loaded, &linfo));
    CHECK(linfo.slot_generation == 1 && linfo.active_slot == 1 && loaded.last_good.id == "g1");

    // Corrupting slot.a too refuses without clobbering.
    std::string raw_a = read_raw(dir + "/record.slot.a");
    raw_a[0] = 'X';
    write_raw(dir + "/record.slot.a", raw_a);
    CHECK_REFUSED(record::load(dir, loaded), Code::invalid);
    CHECK_REFUSED(record::save(dir, s2), Code::invalid);

    // Ballast release truncates ballast cleanly.
    bool released = false;
    CHECK_OK(record::release_ballast(dir, &released));
    CHECK(released);
    CHECK_OK(record::inspect_storage(dir, st));
    CHECK(st.ballast_present && st.ballast_size == 0);

    // Slot-mode #1078 recovery: allow_corrupt_overwrite recovers corrupt slots cleanly (both corrupt: the write goes
    // to slot b, as it does whenever slot a is corrupt and neither is valid).
    record::SaveOptions slot_rec;
    slot_rec.allow_corrupt_overwrite = true;
    CHECK_OK(record::save(dir, s2, slot_rec));
    CHECK_OK(record::load(dir, loaded, &linfo));
    CHECK(linfo.slot_generation == 1 && linfo.active_slot == 2 && loaded.last_good.id == "g2");

    // Slot-mode #1078 downgrade protection: newer-minor payload in slot must not be downgraded by normal save/update!
    {
        namespace next = nexuscorerecordnext;
        next::CoreRecordBuilder nb;
        auto* nr = nb.GetRoot();
        CHECK(nr != nullptr);
        next::TableStringEmplace(nb.main, nr->last_good.id, "g-v11", 5);
        nr->epoch = 42;
        CHECK(nb.Lock());
        const std::int64_t n = next::CoreRecordMeasure(nb);
        std::string env(16 + static_cast<std::size_t>(n), '\0');
        auto* p = reinterpret_cast<std::uint8_t*>(env.data());
        std::memcpy(p, "NXCR", 4);
        p[4] = 1; p[5] = 0; p[6] = 1; p[7] = 0;
        next::TableFixedPut32(p + 8, static_cast<std::uint32_t>(n));
        next::TableFixedPut32(p + 12, next::schema_crc32c(p, 12));
        CHECK(next::CoreRecordSave(nb, p + 16, n) == n);

        // Write valid slot frame gen=2 minor=1.1 into slot.b (matching 8192 slot size).
        std::string slot_b(8192, '\0');
        auto* sp = reinterpret_cast<std::uint8_t*>(slot_b.data());
        std::memcpy(sp, "NXRS", 4);
        next::TableFixedPut32(sp + 4, 1);
        for (int b = 0; b < 8; ++b) sp[8 + b] = static_cast<std::uint8_t>((2ULL >> (8 * b)) & 0xffu);
        next::TableFixedPut32(sp + 16, static_cast<std::uint32_t>(env.size()));
        next::TableFixedPut32(sp + 20, next::schema_crc32c(reinterpret_cast<const std::uint8_t*>(env.data()), env.size()));
        next::TableFixedPut32(sp + 24, 0);
        next::TableFixedPut32(sp + 28, next::schema_crc32c(sp, 28));
        std::memcpy(sp + 32, env.data(), env.size());
        write_raw(dir + "/record.slot.b", slot_b);

        CHECK_OK(record::load(dir, loaded, &linfo));
        CHECK(linfo.slot_generation == 2 && linfo.newer_minor && loaded.last_good.id == "g-v11");
        CHECK_REFUSED(record::save(dir, s2), Code::invalid);
        CHECK_REFUSED(record::update(dir, [](record::CoreRecord&) { return Status{}; }), Code::invalid);
        CHECK_REFUSED(record::save(dir, s2, slot_rec), Code::invalid);
        record::SaveOptions allow_dg;
        allow_dg.allow_minor_downgrade = true;
        CHECK_OK(record::save(dir, s2, allow_dg));
        CHECK_OK(record::load(dir, loaded, &linfo));
        CHECK(linfo.slot_generation == 3 && !linfo.newer_minor && loaded.last_good.id == "g2");
        // Advance slot.b to minor 0 (gen 4) as well so both slots hold compatible minor 0.
        CHECK_OK(record::save(dir, s2));
    }

    // Single Surviving Slot Orientation 1: delete slot.a (leaving slot.b gen 4 active) -> save() repairs slot.a
    // and immediate reopen sees generation 5 without writing legacy <root>/record!
    fs::remove(dir + "/record.slot.a");
    fs::remove(dir + "/record");
    record::CoreRecord s3 = s2;
    CHECK_OK(record::shun_build(s3, "b-x", "err", 77));
    CHECK_OK(record::save(dir, s3));
    CHECK(!fs::exists(dir + "/record"));
    CHECK(fs::exists(dir + "/record.slot.a") && fs::file_size(dir + "/record.slot.a") == 8192);
    CHECK_OK(record::load(dir, loaded, &linfo));
    CHECK(linfo.slot_generation == 5 && linfo.active_slot == 1 && record::is_shunned(loaded, "b-x"));

    // Orientation 2: delete slot.b (leaving slot.a gen 5 active) -> update() repairs slot.b -> gen 6.
    fs::remove(dir + "/record.slot.b");
    CHECK_OK(record::update(dir, [](record::CoreRecord& r) { return record::shun_build(r, "b-y", "err2", 88); }));
    CHECK(!fs::exists(dir + "/record"));
    CHECK(fs::exists(dir + "/record.slot.b") && fs::file_size(dir + "/record.slot.b") == 8192);
    CHECK_OK(record::load(dir, loaded, &linfo));
    CHECK(linfo.slot_generation == 6 && linfo.active_slot == 2 && record::is_shunned(loaded, "b-y"));

    // Orientation 1 with update(), and Orientation 2 with save().
    fs::remove(dir + "/record.slot.a");
    CHECK_OK(record::update(dir, [](record::CoreRecord& r) { return record::shun_build(r, "b-z", "err3", 99); }));
    CHECK(!fs::exists(dir + "/record") && fs::exists(dir + "/record.slot.a"));
    CHECK_OK(record::load(dir, loaded, &linfo));
    CHECK(linfo.slot_generation == 7 && linfo.active_slot == 1 && record::is_shunned(loaded, "b-z"));

    fs::remove(dir + "/record.slot.b");
    CHECK_OK(record::save(dir, s1));
    CHECK(!fs::exists(dir + "/record") && fs::exists(dir + "/record.slot.b"));
    CHECK_OK(record::load(dir, loaded, &linfo));
    CHECK(linfo.slot_generation == 8 && linfo.active_slot == 2 && loaded.last_good.id == "g1");

    // Corrupt single surviving slot (other slot deleted): normal save/update refused without creating missing slot;
    // explicit allow_corrupt_overwrite repairs missing slot cleanly.
    fs::remove(dir + "/record.slot.a");
    std::string bad_b = read_raw(dir + "/record.slot.b");
    bad_b[0] = 'X';
    write_raw(dir + "/record.slot.b", bad_b);
    CHECK_REFUSED(record::save(dir, s1), Code::invalid);
    CHECK(!fs::exists(dir + "/record.slot.a") && !fs::exists(dir + "/record"));
    CHECK_OK(record::save(dir, s2, slot_rec));
    CHECK(fs::exists(dir + "/record.slot.a"));
    CHECK_OK(record::load(dir, loaded, &linfo));
    CHECK(linfo.slot_generation == 1 && linfo.active_slot == 1 && loaded.last_good.id == "g2");
}

void slice1_corrupt_zero_legacy_and_locked_ballast(const std::string& base) {
    const std::string dir = base + "-slice1";
    fs::remove_all(dir);
    fs::create_directories(dir);

    // 1) Write valid legacy <root>/record first, then create 1-corrupt + 1-all-zero slot files:
    //    load() and init_survival_storage() MUST recover from valid legacy <root>/record!
    record::CoreRecord leg;
    leg.next_frame_seq = 9;
    leg.last_good.id = "legacy-good-build";
    CHECK_OK(record::save(dir, leg));
    CHECK(fs::exists(dir + "/record"));

    write_raw(dir + "/record.slot.a", std::string(8192, 'X'));   // SlotKind::corrupt
    write_raw(dir + "/record.slot.b", std::string(8192, '\0'));  // SlotKind::empty (preallocated zeros)

    record::CoreRecord out;
    CHECK_OK(record::load(dir, out));
    CHECK(out.last_good.id == "legacy-good-build" && out.next_frame_seq == 9);

    // 2) Without a valid legacy <root>/record, 1-corrupt + 1-zero is a first write torn by a power loss: no write
    //    ever finished, so there is no record yet (it used to refuse, and the root was bricked: review H1). The
    //    next save goes to the empty slot, and the torn one is kept until the write after.
    fs::remove(dir + "/record");
    CHECK_OK(record::load(dir, out, nullptr, true));
    CHECK(out.last_good.id.empty());
    CHECK_OK(record::load(dir, out));
    record::CoreRecord first;
    first.last_good.id = "first-good-build";
    CHECK_OK(record::save(dir, first));
    CHECK(read_raw(dir + "/record.slot.a") == std::string(8192, 'X'));
    CHECK_OK(record::load(dir, out));
    CHECK(out.last_good.id == "first-good-build");

    // Restore legacy <root>/record and verify init_survival_storage seeds slots from it cleanly!
    fs::remove(dir + "/record.slot.a");
    fs::remove(dir + "/record.slot.b");
    CHECK_OK(record::save(dir, leg));
    write_raw(dir + "/record.slot.a", std::string(8192, 'X'));
    write_raw(dir + "/record.slot.b", std::string(8192, '\0'));
    record::SurvivalOptions sopts;
    sopts.slot_bytes = 8192;
    sopts.ballast_bytes = 16384;
    CHECK_OK(record::init_survival_storage(dir, sopts));
    CHECK_OK(record::load(dir, out));
    CHECK(out.last_good.id == "legacy-good-build");

    // 3) release_ballast MUST acquire record.lock (refuses Code::busy when record.lock is held externally)!
    {
        platform::Lock ext_lock;
        CHECK_OK(platform::Lock::try_acquire(dir + "/record.lock", ext_lock));
        bool rel = false;
        CHECK_REFUSED(record::release_ballast(dir, &rel), Code::busy);
        CHECK(!rel && fs::exists(dir + "/ballast"));
    }
    bool rel2 = false;
    CHECK_OK(record::release_ballast(dir, &rel2));
    CHECK(rel2 && fs::file_size(dir + "/ballast") == 0);
}

record::CoreRecord make_exact_slot_record(std::uint64_t slot_bytes, bool overflow_by_one, std::string& out_wire) {
    record::CoreRecord rec;
    rec.last_good = {"b1", "apps/b1", 1, 0, 1, 1};
    rec.good_ring = {rec.last_good};
    rec.has_handover = true;
    const std::size_t target_enc = static_cast<std::size_t>(slot_bytes - 32 + (overflow_by_one ? 1 : 0));
    std::size_t ho_len = 0;
    if (slot_bytes > record::max_handover_bytes + 64) {
        rec.held_processes.push_back({"h1", "ai", "w1", 10, 11, 1,
                                      std::vector<std::uint8_t>(record::max_handover_bytes, 0x33)});
    }
    std::string base_wire;
    CHECK_OK(record::encode_for_slot(rec, base_wire, record::max_record_bytes));
    CHECK(base_wire.size() <= target_enc);
    ho_len = target_enc - base_wire.size();
    for (int iter = 0; iter < 64; ++iter) {
        rec.handover.assign(ho_len, 0x42);
        std::string cur;
        CHECK_OK(record::encode_for_slot(rec, cur, record::max_record_bytes));
        if (cur.size() == target_enc) {
            out_wire = std::move(cur);
            return rec;
        }
        if (cur.size() < target_enc) {
            ho_len += (target_enc - cur.size());
        } else {
            const std::size_t diff = cur.size() - target_enc;
            CHECK(ho_len >= diff);
            ho_len -= diff;
        }
    }
    CHECK(false);
    return rec;
}

void slot_budget_boundaries_and_legacy_oversized(const std::string& base) {
    phase("slot_budget_boundaries_and_legacy_oversized");

    // 1. Exact-boundary tests for 4 KiB, 8 KiB, 64 KiB, and 4 MiB (> default 3 MiB).
    for (std::uint64_t cap : {std::uint64_t(4096), std::uint64_t(8192), std::uint64_t(65536),
                              std::uint64_t(4) << 20}) {
        std::string exact_wire, over_wire;
        const record::CoreRecord exact = make_exact_slot_record(cap, false, exact_wire);
        const record::CoreRecord over = make_exact_slot_record(cap, true, over_wire);
        CHECK(32 + exact_wire.size() == cap);
        CHECK(32 + over_wire.size() == cap + 1);

        CHECK_OK(record::validate_for_slot(exact, cap));
        CHECK_REFUSED(record::validate_for_slot(over, cap), Code::too_long);
        std::string enc;
        CHECK_OK(record::encode_for_slot(exact, enc, cap));
        CHECK(enc == exact_wire);
        CHECK_REFUSED(record::encode_for_slot(over, enc, cap), Code::too_long);

        const std::string sdir = base + "-exact-" + std::to_string(cap);
        fs::remove_all(sdir);
        CHECK_OK(record::init_survival_storage(sdir, {0, cap}));
        CHECK_OK(record::save(sdir, exact));
        record::CoreRecord loaded;
        CHECK_OK(record::load(sdir, loaded));
        CHECK(same_record(exact, loaded));

        // 1 byte over real slot capacity is refused atomically without clobbering exact.
        CHECK_REFUSED(record::save(sdir, over), Code::too_long);
        CHECK_REFUSED(record::update(sdir, [&](record::CoreRecord& r) {
            r.handover = over.handover;
            return Status{};
        }), Code::too_long);
        CHECK_OK(record::load(sdir, loaded));
        CHECK(same_record(exact, loaded));

        // Explicit WriteOptions::slot_bytes also enforces a tighter budget on save/update.
        if (cap > record::min_slot_bytes) {
            record::WriteOptions tight;
            tight.slot_bytes = cap - 1024;
            CHECK_REFUSED(record::save(sdir, exact, tight), Code::too_long);
            CHECK_OK(record::load(sdir, loaded));
            CHECK(same_record(exact, loaded));
        }
        fs::remove_all(sdir);
    }

    // 2. Real slot size > 3 MiB: default validate()/encode() refuse at 3 MiB, while real 4 MiB slots + mutators pass.
    record::CoreRecord big;
    const std::vector<std::uint8_t> chunk(std::size_t(1600) << 10, 0x55);
    CHECK_OK(record::upsert_held(big, {"h1", "ai", "w1", 10, 11, 1, chunk}, std::uint64_t(4) << 20));
    CHECK_OK(record::upsert_held(big, {"h2", "ai", "w2", 12, 13, 1, chunk}, std::uint64_t(4) << 20));
    CHECK_REFUSED(record::validate(big), Code::too_long);
    std::string dummy_enc;
    CHECK_REFUSED(record::encode(big, dummy_enc), Code::too_long);
    CHECK_OK(record::validate_for_slot(big, std::uint64_t(4) << 20));

    const std::string dir4m = base + "-4mib";
    fs::remove_all(dir4m);
    CHECK_OK(record::init_survival_storage(dir4m, {0, std::uint64_t(4) << 20}));
    CHECK_OK(record::save(dir4m, big));
    record::CoreRecord loaded4m;
    CHECK_OK(record::load(dir4m, loaded4m));
    CHECK(same_record(big, loaded4m));
    CHECK_OK(record::update(dir4m, [&](record::CoreRecord& r) {
        return record::set_handover(r, std::vector<std::uint8_t>(std::size_t(512) << 10, 0x77),
                                    std::uint64_t(4) << 20);
    }));
    CHECK_OK(record::load(dir4m, loaded4m));
    CHECK(loaded4m.held_processes.size() == 2 && loaded4m.handover.size() == (std::size_t(512) << 10));
    fs::remove_all(dir4m);

    // 3. Legacy oversized decode/load (> 3 MiB): decode(), load(), load_snapshot(), load_all_recoverable() all succeed.
    std::string legacy_wire;
    CHECK_OK(record::encode_for_slot(big, legacy_wire, std::uint64_t(4) << 20));
    CHECK(legacy_wire.size() > record::default_slot_bytes);
    record::CoreRecord dec;
    record::LoadInfo dec_info;
    CHECK_OK(record::decode(legacy_wire, dec, &dec_info));
    CHECK(dec_info.found && same_record(big, dec));

    const std::string ldir = base + "-legacy-oversized";
    fs::remove_all(ldir);
    fs::create_directories(ldir);
    write_raw(ldir + "/record", legacy_wire);
    record::CoreRecord lrec, srec;
    CHECK_OK(record::load(ldir, lrec, &dec_info));
    CHECK(dec_info.found && same_record(big, lrec));
    CHECK_OK(record::load_snapshot(ldir, srec, &dec_info));
    CHECK(dec_info.found && same_record(big, srec));
    std::vector<record::CoreRecord> all_rec;
    CHECK_OK(record::load_all_recoverable(ldir, all_rec));
    CHECK(all_rec.size() == 1 && same_record(big, all_rec[0]));

    // Decode still enforces field validation (without write budget) on > 3 MiB payloads.
    {
        namespace wire = nexuscorerecord;
        wire::CoreRecordBuilder b;
        auto* r = b.GetRoot();
        CHECK(r != nullptr);
        for (int i = 0; i < 2; ++i) {
            auto* sh = wire::CoreRecordShunAdd(b.main, r->shun);
            CHECK(sh != nullptr);
            wire::TableStringEmplace(b.main, sh->id, "dup-id", 6);
        }
        auto* hp1 = wire::CoreRecordHeldProcessesAdd(b.main, r->held_processes);
        auto* hp2 = wire::CoreRecordHeldProcessesAdd(b.main, r->held_processes);
        CHECK(hp1 != nullptr && hp2 != nullptr);
        wire::TableStringEmplace(b.main, hp1->id, "h1", 2);
        wire::TableStringEmplace(b.main, hp2->id, "h2", 2);
        std::memcpy(wire::TableBytesEmplace(b.main, hp1->metadata, static_cast<std::int64_t>(chunk.size())),
                    chunk.data(), chunk.size());
        std::memcpy(wire::TableBytesEmplace(b.main, hp2->metadata, static_cast<std::int64_t>(chunk.size())),
                    chunk.data(), chunk.size());
        CHECK(b.Lock());
        const std::int64_t n = wire::CoreRecordMeasure(b);
        CHECK(n > static_cast<std::int64_t>(record::default_slot_bytes));
        std::string bad_wire(16 + static_cast<std::size_t>(n), '\0');
        auto* p = reinterpret_cast<std::uint8_t*>(bad_wire.data());
        std::memcpy(p, "NXCR", 4);
        p[4] = 1; p[5] = 0; p[6] = 0; p[7] = 0;
        wire::TableFixedPut32(p + 8, static_cast<std::uint32_t>(n));
        wire::TableFixedPut32(p + 12, wire::schema_crc32c(p, 12));
        CHECK(wire::CoreRecordSave(b, p + 16, n) == n);
        record::CoreRecord bad_out;
        CHECK_REFUSED(record::decode(bad_wire, bad_out), Code::invalid);
    }
    fs::remove_all(ldir);
}

}  // namespace

// A fresh install whose first write is torn by a power loss is not bricked; an unreadable record is reset by hand,
// its bytes kept; a start with no room for the ballast goes on without it (CoreRecord.tla: FirstTearReadable,
// ResetRecord, StartSurvivesFullDisk).
void torn_first_write_reset_and_ballast(const std::string& base) {
    std::printf("-- a torn first write, a reset, no room for the ballast\n");
    const std::string dir = base + "-torn";
    fs::remove_all(dir);
    record::SurvivalOptions sopts;
    sopts.slot_bytes = 8192;
    sopts.ballast_bytes = 16384;
    CHECK_OK(record::init_survival_storage(dir, sopts));
    record::CoreRecord first;
    first.last_good.id = "first";
    record::WriteOptions torn;
    torn.stop_after_step = 1;
    CHECK(!record::save(dir, first, torn).ok());
    record::StorageStatus st;
    CHECK_OK(record::inspect_storage(dir, st));
    CHECK(st.slot_kind[0] == "corrupt" && st.slot_kind[1] == "empty");
    record::CoreRecord out;
    CHECK_OK(record::load(dir, out));
    CHECK(out.last_good.id.empty());
    CHECK_OK(record::save(dir, first));
    CHECK_OK(record::inspect_storage(dir, st));
    CHECK(st.slot_kind[0] == "corrupt" && st.slot_kind[1] == "valid" && st.slot_generation[1] == 1);
    // A write torn after that leaves the record as it was.
    record::CoreRecord second = first;
    second.last_good.id = "second";
    CHECK(!record::save(dir, second, torn).ok());
    CHECK_OK(record::load(dir, out));
    CHECK(out.last_good.id == "first");

    // H1: oversized corrupt slot (> max_record_bytes) and 0-byte corrupt slots must still reset cleanly.
    {
        const std::string h1 = base + "-h1-reset";
        fs::remove_all(h1);
        CHECK_OK(record::init_survival_storage(h1, sopts));
        write_raw(h1 + "/record.slot.a", "Q");
        fs::resize_file(h1 + "/record.slot.a", record::max_record_bytes + 4096);
        write_raw(h1 + "/record.slot.b", std::string(8192, 'Q'));
        CHECK(!record::load(h1, out).ok());
        std::vector<std::string> h1_kept;
        CHECK_OK(record::reset_storage(h1, h1_kept));
        CHECK_OK(record::load(h1, out, nullptr, true));
        // 0-byte corrupt slots must also reset so load(..., allow_missing=true) succeeds.
        write_raw(h1 + "/record.slot.a", "");
        write_raw(h1 + "/record.slot.b", "");
        CHECK(!record::load(h1, out).ok());
        CHECK_OK(record::reset_storage(h1, h1_kept));
        CHECK_OK(record::load(h1, out, nullptr, true));
        fs::remove_all(h1);
    }
    CHECK_OK(record::save(dir, second));
    CHECK_OK(record::load(dir, out));
    CHECK(out.last_good.id == "second");

    // A write torn over an older record that differs from the new one only in its second half: the slot must read
    // corrupt, never as the old record under the new generation (slot frames version 1 checked the payload with
    // CRC32C, the same for every payload that ends with its own CRC32C, so it read valid, and the next write went
    // over the newest record).
    {
        const std::string tdir = base + "-residue";
        fs::remove_all(tdir);
        CHECK_OK(record::init_survival_storage(tdir, sopts));
        record::CoreRecord r;
        r.last_good = {"b1", "apps/b", 1, 0, 1, 1};
        r.good_ring = {r.last_good};
        r.held_processes.push_back({"h1", "ai", "walk", 100, 200, 1, {}});
        CHECK_OK(record::set_handover(r, {2}));
        CHECK_OK(record::save(tdir, r));
        CHECK_OK(record::set_handover(r, {3}));
        CHECK_OK(record::save(tdir, r));
        CHECK(!record::save(tdir, r, torn).ok());
        record::StorageStatus rs;
        CHECK_OK(record::inspect_storage(tdir, rs));
        CHECK(rs.slot_kind[0] == "corrupt" && rs.slot_kind[1] == "valid" && rs.slot_generation[1] == 2);
        record::CoreRecord got;
        CHECK_OK(record::load(tdir, got));
        CHECK(got.handover.size() == 1 && got.handover[0] == 3);
    }

    // A readable record is not reset.
    std::vector<std::string> kept;
    CHECK_REFUSED(record::reset_storage(dir, kept), Code::exists);
    // Both slots unreadable: refused until a person resets it; the bytes are kept beside it.
    const std::string junk(8192, 'Q');
    write_raw(dir + "/record.slot.a", junk);
    write_raw(dir + "/record.slot.b", junk);
    CHECK_REFUSED(record::load(dir, out), Code::invalid);
    CHECK_OK(record::reset_storage(dir, kept));
    CHECK(kept.size() == 2 && read_raw(dir + "/record.slot.a.bad-1") == junk && read_raw(dir + "/record.slot.b.bad-1") == junk);
    CHECK_OK(record::load(dir, out, nullptr, true));
    CHECK(out.last_good.id.empty());
    CHECK_OK(record::save(dir, first));
    CHECK_OK(record::load(dir, out));
    CHECK(out.last_good.id == "first");

    // No room for the ballast (asked for more than the volume has): the storage is made without it, not refused.
    const std::string full = base + "-full";
    fs::remove_all(full);
    record::SurvivalOptions huge = sopts;
    huge.ballast_bytes = std::uint64_t(1) << 60;
    CHECK_OK(record::init_survival_storage(full, huge));
    CHECK(fs::exists(full + "/record.slot.a") && !fs::exists(full + "/ballast"));
    // A ballast given up (released on a full disk) is grown back only with room to spare, never at the cost of the
    // start.
    CHECK_OK(record::init_survival_storage(full, sopts));
    CHECK(fs::exists(full + "/ballast") && fs::file_size(full + "/ballast") == 16384);
    bool released = false;
    CHECK_OK(record::release_ballast(full, &released));
    CHECK(released && fs::file_size(full + "/ballast") == 0);
    CHECK_OK(record::init_survival_storage(full, huge));
    CHECK(fs::file_size(full + "/ballast") == 0);
}

int main() {
    const std::string root = fs::absolute("record-root").string();
    fs::remove_all(root);
    fs::remove_all(root + "-corrupt");
    fs::remove_all(root + "-io");
    fs::remove_all(root + "-evolve");
    fs::remove_all(root + "-crash");
    fs::remove_all(root + "-trans");
    fs::remove_all(root + "-cfg");
    roundtrip_and_missing(root);
    corruption_and_versions(root);
    additive_evolution(root);
    lock_and_crash_recovery(root);
    transitions_and_refusals(root);
    config_reader(root);
    good_ring_and_ping_pong_slots(root);
    slice1_corrupt_zero_legacy_and_locked_ballast(root);
    torn_first_write_reset_and_ballast(root);
    slot_budget_boundaries_and_legacy_oversized(root);
    return check::finish("core_record_test");
}
