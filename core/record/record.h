// nexus core, layer 3: core record, survival storage (good_ring, ballast, ping-pong slots), and core config.
// Plain C++17 over layer 1 (platform/platform.h) and schema's generated C++17 variable tables
// (core/schema/record/CoreRecord.schema, checked in under core/gen/). Held to its rules by
// core/models/CoreRecord.tla and bound to it by core/tests/record_walk.cpp (CoreRecordTrace.tla).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include "platform/platform.h"

namespace nexus::core::record {

using platform::Status;
inline constexpr std::uint16_t format_major = 1, format_minor = 0;
inline constexpr std::size_t max_record_bytes = std::size_t(16) << 20, max_handover_bytes = std::size_t(2) << 20,
                             max_config_bytes = std::size_t(64) << 10, max_good_ring = 3;
inline constexpr std::uint64_t default_ballast_bytes = std::uint64_t(64) << 20,
                               default_slot_bytes = std::uint64_t(3) << 20, min_slot_bytes = 4096;

struct BuildInfo {
    std::string id, path; std::uint32_t iface_major = 0, iface_minor = 0;
    std::uint64_t store_version = 0, min_store_version = 0;
};
struct ShunEntry { std::string id, reason; std::int64_t at_ms = 0; std::uint32_t count = 1; };
struct Probation { bool active = false; BuildInfo candidate; std::int64_t started_at_ms = 0, deadline_ms = 0; std::string previous_last_good; };
struct HeldProcess { std::string id, kind, tag; std::uint64_t pid = 0, start_token = 0, generation = 0; std::vector<std::uint8_t> metadata; };
struct CoreRecord {
    BuildInfo last_good;
    std::vector<BuildInfo> good_ring;
    std::vector<ShunEntry> shun;
    Probation probation;
    std::vector<HeldProcess> held_processes;
    bool has_handover = false;
    std::vector<std::uint8_t> handover;
    std::string rescue_build;
    std::string rescue_reason;
    std::uint64_t next_frame_seq = 1;
};
struct LoadInfo {
    bool found = false; std::uint16_t major = 0, minor = 0; std::int32_t unknown_fields = 0;
    bool newer_minor = false; std::uint64_t slot_generation = 0; int active_slot = 0;
};
struct SurvivalOptions {
    std::uint64_t ballast_bytes = default_ballast_bytes;
    std::uint64_t slot_bytes = default_slot_bytes;
};
struct StorageStatus {
    bool slots_present = false; int active_slot = 0; std::uint64_t generation = 0;
    bool ballast_present = false; std::uint64_t ballast_size = 0;
    // Each slot (a, b): "missing", "empty", "valid", "corrupt" or "unreadable" (an I/O error), and its generation when
    // valid (CoreRecord.tla's slot layout).
    std::string slot_kind[2];
    std::uint64_t slot_generation[2] = {0, 0};
};
struct WriteOptions {
    // Test only: stop as a power loss would. On the legacy `record` file, after the durable_replace step named; on
    // the slots, after the first half of the new frame is written over the target slot (a torn write).
    int stop_after_step = 0; void (*step_seen)(int, void*) = nullptr; void* step_context = nullptr;
    platform::EmergencyFdReserve* fd_reserve = nullptr;
    bool allow_minor_downgrade = false; bool allow_corrupt_overwrite = false;
    // Optional explicit write budget (0 resolves from disk slots when present, or default_slot_bytes otherwise).
    std::uint64_t slot_bytes = 0;
};
using SaveOptions = WriteOptions;
struct Config {
    bool found = false; std::size_t unknown_keys = 0;
    std::int64_t first_start_deadline_ms = 60000, first_start_poll_ms = 100, probation_ms = 120000;
    // An application side that leaves core's heartbeats unanswered this long is hung (core beats a fifth as often).
    std::int64_t heartbeat_timeout_ms = 5000;
    std::uint64_t ballast_bytes = default_ballast_bytes, slot_bytes = default_slot_bytes;
};

// Pure validation, state transitions, and versioned envelope + schema wire codec.
Status validate(const CoreRecord& rec);
Status validate_fields(const CoreRecord& rec);
Status validate_for_slot(const CoreRecord& rec, std::uint64_t slot_bytes = default_slot_bytes);
bool is_shunned(const CoreRecord& rec, const std::string& id);
Status set_last_good(CoreRecord& rec, const BuildInfo& build, std::uint64_t slot_bytes = default_slot_bytes);
Status begin_probation(CoreRecord& rec, const BuildInfo& candidate, std::int64_t started_at_ms, std::int64_t deadline_ms, std::uint64_t slot_bytes = default_slot_bytes);
Status commit_probation(CoreRecord& rec, std::uint64_t slot_bytes = default_slot_bytes);
Status rollback_probation(CoreRecord& rec, const std::string& reason, std::int64_t at_ms, std::uint64_t slot_bytes = default_slot_bytes);
Status step_back_good_ring(CoreRecord& rec, const std::string& reason, std::int64_t at_ms, std::uint64_t slot_bytes = default_slot_bytes);
Status shun_build(CoreRecord& rec, const std::string& id, const std::string& reason, std::int64_t at_ms, std::uint64_t slot_bytes = default_slot_bytes);
Status unshun_build(CoreRecord& rec, const std::string& id);
Status upsert_held(CoreRecord& rec, const HeldProcess& proc, std::uint64_t slot_bytes = default_slot_bytes);
Status remove_held(CoreRecord& rec, const std::string& id);
Status set_handover(CoreRecord& rec, const std::vector<std::uint8_t>& bytes, std::uint64_t slot_bytes = default_slot_bytes);
bool take_handover(CoreRecord& rec, std::vector<std::uint8_t>& out);
Status encode(const CoreRecord& rec, std::string& out);
Status encode_for_slot(const CoreRecord& rec, std::string& out, std::uint64_t slot_bytes = default_slot_bytes);
Status decode(const std::string& bytes, CoreRecord& out, LoadInfo* info = nullptr);

// Locked atomic disk persistence (`<root>/record`, `<root>/record.slot.a|b`, `<root>/ballast`, `<root>/record.lock`)
// and plain `key value` config (`<root>/config`).
// Makes the two slots (zero-filled) and the ballast. The ballast is made, or grown back after it was given up on a
// full disk, only while the volume has room to spare for it (free space at least twice its size); otherwise it is
// left as it is, and that is no failure: a start on a full disk goes on without it.
Status init_survival_storage(const std::string& root, const SurvivalOptions& opts = {});
// `core reset-record`: an unreadable record is moved aside (each slot, and a legacy `record`, copied to
// <name>.bad-<n>; `kept` names the copies) and the slots made empty again: the root starts with no record. Refused
// (exists) for a record that can be read.
Status reset_storage(const std::string& root, std::vector<std::string>& kept);
Status release_ballast(const std::string& root, bool* released = nullptr);
Status inspect_storage(const std::string& root, StorageStatus& out);
Status load(const std::string& root, CoreRecord& out, LoadInfo* info = nullptr, bool allow_missing = false);
Status load_snapshot(const std::string& root, CoreRecord& out, LoadInfo* info = nullptr, bool allow_missing = false);
Status load_all_recoverable(const std::string& root, std::vector<CoreRecord>& out);
Status save(const std::string& root, const CoreRecord& rec, const WriteOptions& opts = {});
Status update(const std::string& root, const std::function<Status(CoreRecord&)>& fn, const WriteOptions& opts = {});
Status parse_config(const std::string& text, const std::string& source, Config& out);
Status load_config(const std::string& root, Config& out);

}  // namespace nexus::core::record
