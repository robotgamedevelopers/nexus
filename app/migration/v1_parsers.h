// Exact v1.0.38 on-disk binary & text codecs, synthetic fixture encoders, and non-destructive
// O_NOFOLLOW SHA-256 baseline manifest scanner for macOS Client + macOS/Linux Server.
#pragma once

#include "v1_types.h"
#include "../bus/traits.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::migration {

// SHA-256 hex digest of arbitrary bytes.
std::string sha256_hex_of(const void* data, std::size_t len);
inline std::string sha256_hex_str(std::string_view s) { return sha256_hex_of(s.data(), s.size()); }

// The newest reader byte these readers know for a v1 store record and snapshot (v1.0.80 store::kRecordReader,
// kSnapshotReader): a record or snapshot that needs a newer reader is refused.
inline constexpr std::uint8_t kV1RecReader = 3u;
inline constexpr std::uint8_t kV1SnapReader = 4u;

// ---- v1.0.38 Store binary codec (NXSN v1 snapshot + log records, formats 1..4, tags 0xA1..0xAE) ----

std::vector<std::uint8_t> encode_v1_snapshot_payload(const V1StoreState& st);
std::vector<std::uint8_t> encode_v1_snapshot_file(std::uint64_t seq, const std::vector<std::uint8_t>& payload);
std::vector<std::uint8_t> encode_v1_record_payload(std::uint64_t session_id,
                                                   const std::vector<V1Change>& changes,
                                                   std::string_view client = {},
                                                   std::uint64_t client_num = 0);
std::vector<std::uint8_t> encode_v1_log_record(std::uint64_t seq, const std::vector<std::uint8_t>& payload);

std::string encode_v1_own_key(std::string_view ai, const V1Ownership& own);
std::string encode_v1_duty_key(std::string_view ai, std::uint64_t seq, const V1Presence& pres);

[[nodiscard]] Status parse_v1_store_bytes(const std::vector<std::uint8_t>& snapshot_bytes,
                                          bool has_snapshot,
                                          const std::vector<std::uint8_t>& log_bytes,
                                          bool has_log,
                                          V1StoreState& out);

// ---- v1.0.38 Notes codec ("nexus-notes 1\n" / "nexus-notes 2\n") ----

std::string encode_v1_notes(const V1NotesState& notes);
[[nodiscard]] Status parse_v1_notes_text(std::string_view text, V1NotesState& out);

// ---- v1.0.38 Server text configs (config, drivers, credits, house) ----

[[nodiscard]] Status parse_v1_server_config(std::string_view text, V1ServerSettings& out);
[[nodiscard]] Status parse_v1_drivers(std::string_view text, V1DriverTable& out);
[[nodiscard]] Status parse_v1_credits(std::string_view text, std::uint64_t now_s,
                                      std::vector<V1CreditEntry>& out);
[[nodiscard]] Status parse_v1_house(std::string_view text, std::vector<V1HouseRecord>& out);

// ---- v1.0.38 macOS Client text stores (~/.nexus/client) ----

std::string encode_v1_kept_drafts(const std::vector<V1KeptDraft>& drafts);
std::string encode_v1_composers(const std::vector<V1ComposerEntry>& composers);

[[nodiscard]] Status parse_v1_client_config(std::string_view text, V1ClientConfig& out);
[[nodiscard]] Status parse_v1_kept_drafts(std::string_view text, std::vector<V1KeptDraft>& out);
[[nodiscard]] Status parse_v1_composers(std::string_view text, std::vector<V1ComposerEntry>& out);
[[nodiscard]] Status parse_v1_tab_order(std::string_view text, std::vector<std::string>& out);
[[nodiscard]] Status parse_v1_selected_tab(std::string_view text, std::string& out);
[[nodiscard]] Status parse_v1_text_scale(std::string_view text, std::string& out);
[[nodiscard]] Status parse_v1_hide_mode(std::string_view text, bool& hide_out);
[[nodiscard]] Status parse_v1_terminals(std::string_view text, std::vector<std::string>& out);

// ---- Non-destructive O_NOFOLLOW SHA-256 baseline manifest & full v1 world loader ----

struct V1LoadPaths {
    HostKind host = HostKind::Linux;
    std::string home_dir;
    std::string v1_server_dir;
    std::string v1_client_dir;
    std::string server_service_unit_path;
    std::string macos_client_plist_path;
    // The migration's one clock (roadmap row 5.5): a run reads it once, into V1World::now_ms, and every time it
    // writes or compares (credit holds, the probation window, migrated bus stamps) comes from that read. Null is the
    // wall clock; a test passes its own. There is no constant time anywhere on this path.
    const nexus::app::bus::Clock* clock = nullptr;
};

// The clock a run uses: paths.clock, or the wall clock when it is null.
const nexus::app::bus::Clock& migration_clock(const V1LoadPaths& paths) noexcept;

[[nodiscard]] Status capture_v1_manifest(const V1LoadPaths& paths,
                                         const V1Registry* known_registry,
                                         V1ChecksumManifest& out);

[[nodiscard]] Status verify_v1_manifest(const V1LoadPaths& paths,
                                        const V1Registry* known_registry,
                                        const V1ChecksumManifest& expected);

[[nodiscard]] Status stat_v1_regular_nofollow(const std::string& path,
                                              bool& exists,
                                              std::uint64_t& size_out,
                                              std::int64_t& mtime_ns_out,
                                              std::uint64_t& ino_out,
                                              std::string& sha256_hex_out);

[[nodiscard]] Status check_v1_flock_not_busy(const std::string& lock_target);

[[nodiscard]] Status load_v1_world(const V1LoadPaths& paths, V1World& out);
[[nodiscard]] Status load_v1_world_quiesced(const V1LoadPaths& paths,
                                            V1World& out,
                                            bool quiesce_locks_held);

} // namespace nexus::app::migration
