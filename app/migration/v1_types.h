// Nexus v1.0.38 -> v2 Live State Migration & Handover Rehearsal.
// Value types representing every persistent artifact of macOS Client (~/.nexus/client + launchd overlay)
// and macOS/Linux Server (~/.nexus/server + launchd/systemd) from origin/main (v1.0.38).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::migration {

enum class StatusCode : std::uint8_t {
    Ok = 0,
    Busy = 1,
    Corrupt = 2,
    Refused = 3,
    IoError = 4,
    HealthFailed = 5,
    ConcurrentV1Mutation = 6,
    // A write whose outcome is unknown: its new bytes are in place but not known durable (the final directory sync
    // failed after the rename). Never "nothing written": what a later read of the disk finds decides.
    Uncertain = 7,
};

const char* status_code_name(StatusCode code) noexcept;

struct [[nodiscard]] Status {
    StatusCode code = StatusCode::Ok;
    std::string message;
    std::string fix;

    bool ok() const noexcept { return code == StatusCode::Ok; }

    static Status Ok() { return {}; }
    static Status Busy(std::string msg, std::string fix_hint = {}) {
        return {StatusCode::Busy, std::move(msg), std::move(fix_hint)};
    }
    static Status Corrupt(std::string msg, std::string fix_hint = {}) {
        return {StatusCode::Corrupt, std::move(msg), std::move(fix_hint)};
    }
    static Status Refused(std::string msg, std::string fix_hint = {}) {
        return {StatusCode::Refused, std::move(msg), std::move(fix_hint)};
    }
    static Status IoError(std::string msg, std::string fix_hint = {}) {
        return {StatusCode::IoError, std::move(msg), std::move(fix_hint)};
    }
    static Status HealthFailed(std::string msg, std::string fix_hint = {}) {
        return {StatusCode::HealthFailed, std::move(msg), std::move(fix_hint)};
    }
    static Status ConcurrentV1Mutation(std::string msg, std::string fix_hint = {}) {
        return {StatusCode::ConcurrentV1Mutation, std::move(msg), std::move(fix_hint)};
    }
    static Status Uncertain(std::string msg, std::string fix_hint = {}) {
        return {StatusCode::Uncertain, std::move(msg), std::move(fix_hint)};
    }
};

enum class HostKind : std::uint8_t {
    MacOs = 0,
    Linux = 1,
};

struct V1FileDigest {
    std::string scope;      // "server", "client", "ai_home", "ai_memory", "ai_cairn", "service"
    std::string rel_path;
    std::uint64_t size = 0;
    std::int64_t mtime_ns = 0;
    std::uint64_t ino = 0;
    std::string sha256_hex;

    bool operator==(const V1FileDigest& o) const {
        return scope == o.scope && rel_path == o.rel_path && size == o.size &&
               mtime_ns == o.mtime_ns && ino == o.ino && sha256_hex == o.sha256_hex;
    }
    bool operator!=(const V1FileDigest& o) const { return !(*this == o); }
};

struct V1ChecksumManifest {
    std::vector<V1FileDigest> files;
    std::string combined_sha256;

    bool operator==(const V1ChecksumManifest& o) const {
        return files == o.files && combined_sha256 == o.combined_sha256;
    }
    bool operator!=(const V1ChecksumManifest& o) const { return !(*this == o); }
};

// ---- accounts.json & ais.json & credentials.json ----

enum class V1Billing : std::uint8_t {
    Subscription = 0,
    Api = 1,
};

struct V1Account {
    std::string name;
    std::string provider;
    V1Billing billing = V1Billing::Subscription;
    std::string label;
    bool sign_in_on_use = false;
    std::string email;
};

struct V1Instance {
    std::string name;
    std::string machine;
    std::string dir;
};

struct V1Ai {
    std::string name;
    std::vector<std::string> accounts;
    std::string preferred;
    std::vector<V1Instance> instances;
    bool limit = true;
    bool admin = false;
    bool retire_at_idle = true;
    std::string memory_dir;
    std::optional<bool> memory_on;
    std::string cairns_dir;
    std::vector<std::string> old_homes;
    std::optional<unsigned> max_subagents;
};

struct V1Registry {
    int accounts_version = 2;
    int ais_version = 2;
    bool used_legacy_friends_key = false;
    std::vector<V1Account> accounts;
    std::vector<V1Ai> ais;
    std::vector<std::string> limit_keeps_out;
    std::string home_root;
    bool memory_default = true;
    std::optional<unsigned> max_subagents_default;
    bool credentials_present = false;
    std::string credentials_canonical_json;
};

// ---- server/config, drivers, credits, house ----

struct V1Dashboard {
    std::string url;
    std::string name;
    std::string id;  // v1.0.80's explicit profile key (`dashboard id=<id> <url> <name>`); empty: the name is the key
};

struct V1ServerSettings {
    std::string machine;
    std::string claude_path;
    std::string bus_launcher;
    bool prefixed_bus_names = false;
    std::optional<std::vector<std::string>> retire_at_idle;
    std::vector<V1Dashboard> dashboards;
    std::uint64_t asked_every_days = 0;
    bool mock_provider = false;
};

struct V1DriverEntry {
    std::string kind; // "driver", "signin", "ai", "primary", "primary-driver", "primary-resume"
    std::string key;
    std::vector<std::string> words;
    bool used_legacy_friend_word = false;
};

struct V1DriverTable {
    std::vector<V1DriverEntry> entries;
};

struct V1CreditEntry {
    std::string account;
    std::uint64_t reset_at_unix_s = 0;
};

struct V1HouseRecord {
    std::map<std::string, std::string> fields;
};

// ---- server/store (NXSN v1 snapshot + log formats 1..4, tags 0xA1..0xAE) ----

struct V1Entry {
    std::uint8_t kind = 0; // 0=Person, 1=AI, 2=Notice, 3=Tool, 4=Cleared, 5=Bus
    std::string text;
    bool closed = true;
    std::uint32_t account_email_end = 0;
    std::uint32_t detail_start = 0;
    std::string bus_prompt;
    bool answer = false;
    bool continues = false;
    bool peer = false;
    bool compaction = false;
    // When v1 stored it, in ms of the server's wall clock (0: not known, as in every entry written before v1 kept it):
    // v1.0.80 writes it as the last field of the tail of kinds 0 to 3 and 5 (src/store/store.cpp put_entry).
    std::uint64_t at_ms = 0;

    bool operator==(const V1Entry& o) const {
        return kind == o.kind && text == o.text && closed == o.closed &&
               account_email_end == o.account_email_end && detail_start == o.detail_start &&
               bus_prompt == o.bus_prompt && answer == o.answer && continues == o.continues &&
               peer == o.peer && compaction == o.compaction && at_ms == o.at_ms;
    }
};

struct V1DriverState {
    std::uint64_t next_turn = 1;
    std::uint64_t open_turn = 0;
    std::string session;
    std::vector<std::string> waiting;
    bool summary = false;
    std::string session_dir;
    std::optional<std::string> session_account; // 0xA1
    std::string continuation_prompt;            // 0xA3
    std::vector<std::string> exhausted_accounts;
    bool model_limit_pending = false;
    bool working = false;                       // 0xA6
    std::vector<std::uint64_t> waiting_goals;   // 0xA7
    bool goal_turn = false;
    std::vector<std::uint64_t> queued_goals;    // 0xA8
    std::vector<std::string> turn_mail;         // 0xAA
    std::vector<std::string> ended_work;        // 0xAE
    bool driver_live = false;
    std::uint64_t ended_work_id = 0;
    std::uint64_t ended_work_turn = 0;
    std::uint8_t ended_work_repeat = 0;
    std::vector<std::string> ended_work_later;

    bool operator==(const V1DriverState& o) const {
        return next_turn == o.next_turn && open_turn == o.open_turn && session == o.session &&
               waiting == o.waiting && summary == o.summary && session_dir == o.session_dir &&
               session_account == o.session_account && continuation_prompt == o.continuation_prompt &&
               exhausted_accounts == o.exhausted_accounts && model_limit_pending == o.model_limit_pending &&
               working == o.working && waiting_goals == o.waiting_goals && goal_turn == o.goal_turn &&
               queued_goals == o.queued_goals && turn_mail == o.turn_mail && ended_work == o.ended_work &&
               driver_live == o.driver_live && ended_work_id == o.ended_work_id &&
               ended_work_turn == o.ended_work_turn && ended_work_repeat == o.ended_work_repeat &&
               ended_work_later == o.ended_work_later;
    }
};

struct V1SessionInfo {
    std::string ai_name;
    std::string harness;
    std::string account;
    std::string model;
    std::string effort;
    std::string instance;
    bool auto_account = false;  // 0xA2
    std::string goal;           // 0xA4
    std::uint64_t goal_next_ms = 0;
    bool closed = false;        // 0xA5
    std::string name;           // 0xA9
    std::string harness_name;
    std::string prompt_name;
    bool clean = false;         // 0xAB
    bool archived = false;      // 0xAC
    std::uint64_t archived_ms = 0;

    bool operator==(const V1SessionInfo& o) const {
        return ai_name == o.ai_name && harness == o.harness && account == o.account &&
               model == o.model && effort == o.effort && instance == o.instance &&
               auto_account == o.auto_account && goal == o.goal && goal_next_ms == o.goal_next_ms &&
               closed == o.closed && name == o.name && harness_name == o.harness_name &&
               prompt_name == o.prompt_name && clean == o.clean && archived == o.archived &&
               archived_ms == o.archived_ms;
    }
};

struct V1Session {
    std::uint64_t id = 0;
    V1SessionInfo info;
    std::vector<V1Entry> transcript;
    std::vector<std::string> queue;
    V1DriverState driver;

    bool operator==(const V1Session& o) const {
        return id == o.id && info == o.info && transcript == o.transcript &&
               queue == o.queue && driver == o.driver;
    }
};

struct V1Change {
    enum class Kind : std::uint8_t {
        Append = 1,
        Enqueue = 2,
        SetDriver = 3,
        Dequeue = 4,
        SetInfo = 5,
    };
    Kind kind = Kind::Append;
    V1Entry entry;
    std::string prompt;
    V1DriverState driver;
    V1SessionInfo info;
};

struct V1Ownership {
    std::string ai_name;
    std::string id; // "own-<n>"
    std::string what;
    std::string how_to_stop;
    std::uint64_t since_ms = 0;
    std::uint64_t until_ms = 0;
    std::uint64_t session = 0;
    bool active = true; // counter == 1 active, counter >= 2 released
};

struct V1Presence {
    std::string ai_name;
    std::uint64_t seq = 0;
    std::uint8_t duty = 0; // 0=On, 1=Available, 2=Off
    std::uint64_t since_ms = 0;
    std::uint64_t until_ms = 0;
    std::string note;
};

struct V1BusReceipt {
    std::string kind; // "held", "mail", "delivered", "mail-again", "mail-returned", "bus-in", "wake-failed"
    std::string raw_key;
    std::uint64_t counter = 0;
};

// All a session no AI could show holds, which stays in v1: said in numbers, never given to an AI by a guess.
struct V1OfNoAi {
    std::size_t entries = 0;
    std::size_t prompts = 0;     // not sent: the driver's, the queued ones, and the one it was to go on with
    std::size_t messages = 0;    // other AIs' it was not given, or that a cut turn would have had given again
    bool open_turn = false, goal = false, ended_work = false;
};

struct V1StoreState {
    bool present = false;
    std::uint64_t next_session = 1;
    std::uint64_t snapshot_seq = 0;
    std::uint64_t replayed_records = 0;
    std::uint64_t cut_tail_bytes = 0;    // at the log's end, no whole record: as after a crash
    bool log_held_by_snapshot = false;   // the damage is inside what the snapshot holds: nothing is lost
    std::map<std::uint64_t, V1Session> sessions;
    std::map<std::string, std::uint64_t> raw_applied;
    std::vector<V1Ownership> ownerships;
    std::map<std::string, V1Presence> latest_presence;
    std::vector<V1BusReceipt> bus_receipts;
    std::map<std::string, std::uint64_t> client_counters;
    // Sessions no AI could show, taken out of `sessions` for every kind of the import (importer_v1_state.h).
    std::map<std::uint64_t, V1OfNoAi> of_no_ai;
};

// ---- server/notes (wakes, timers, board + attached files) ----

struct V1Wake {
    std::string id;
    std::string author;
    std::string to;
    std::uint64_t posted_ms = 0;
    std::uint64_t due_ms = 0;
    std::string subject;
    std::string body;
    std::string key;
    std::uint64_t session = 0;
    std::uint64_t every_ms = 0;
    std::uint64_t start_ms = 0;
};

struct V1NoteFile {
    std::string name;
    std::uint64_t size = 0;
    std::string sha256_hex;
    std::vector<std::uint8_t> bytes;
};

struct V1BoardNote {
    std::string id;
    std::string author;
    std::string to;
    std::uint64_t posted_ms = 0;
    std::string text;
    std::string taken_by;
    std::uint64_t taken_at_ms = 0;
    std::vector<V1NoteFile> files;
};

struct V1NotesState {
    bool present = false;
    std::uint64_t next_id = 1;
    std::string epoch;
    std::vector<V1Wake> wakes;
    std::vector<V1BoardNote> board;
};

// ---- server/accounts/<acct>/<what> secrets (zeroed on destruction) ----

struct V1SecretFile {
    std::string account;
    std::string what;
    std::string full_path;
    std::vector<std::uint8_t> value;

    V1SecretFile() = default;
    V1SecretFile(const V1SecretFile&) = default;
    V1SecretFile& operator=(const V1SecretFile&) = default;
    V1SecretFile(V1SecretFile&& o) noexcept
        : account(std::move(o.account)),
          what(std::move(o.what)),
          full_path(std::move(o.full_path)),
          value(std::move(o.value)) {}
    V1SecretFile& operator=(V1SecretFile&& o) noexcept {
        if (this != &o) {
            wipe();
            account = std::move(o.account);
            what = std::move(o.what);
            full_path = std::move(o.full_path);
            value = std::move(o.value);
        }
        return *this;
    }
    ~V1SecretFile() { wipe(); }

    void wipe() noexcept {
        volatile std::uint8_t* p = value.empty() ? nullptr : value.data();
        for (std::size_t i = 0; i < value.size(); ++i) {
            p[i] = 0;
        }
        value.clear();
    }
};

// ---- AI homes, memory & cairns ----

struct V1AiArtifactManifest {
    std::string ai_name;
    std::string home_dir;
    std::string memory_dir;
    std::string cairns_dir;
    std::vector<std::string> active_old_homes;
    std::vector<V1FileDigest> memory_files;
    std::vector<V1FileDigest> cairn_files;
};

// ---- Sprint store (S7 streams, cards, consumers, rows, judges) ----

struct V1SprintStream {
    std::string id;
    std::string repo;
    std::string base_branch;
    std::string status;
    std::string canonical_json;
};

struct V1SprintCard {
    std::string id;
    std::string stream_id;
    std::string state;
    std::string assigned_ai;
    std::string base_sha;
    std::string head_sha;
    std::string canonical_json;
};

struct V1SprintRecord {
    std::string id;
    std::string canonical_json;
};

struct V1SprintState {
    bool present = false;
    std::string meta_json;
    std::vector<V1SprintStream> streams;
    std::vector<V1SprintCard> cards;
    std::vector<V1SprintRecord> consumers;
    std::vector<V1SprintRecord> rows;
    std::vector<V1SprintRecord> judges;
};

// ---- macOS Client (~/.nexus/client) ----

struct V1ClientConfig {
    bool present = false;
    std::string server_host = "localhost";
    bool server_set = false;
    std::string nova_config;
    std::string server_command;
};

struct V1KeptDraft {
    std::string server;
    std::string ai;
    std::string draft;
};

struct V1ComposerEntry {
    std::string server;
    std::string ai;
    std::string held;
    std::string draft;
};

struct V1LayoutTab {
    std::string key;
    std::string group;
    std::string detail;
};

struct V1ClientHomeState {
    bool present = false;
    V1ClientConfig config;
    std::vector<V1KeptDraft> kept_drafts;
    std::vector<V1ComposerEntry> composers;
    bool ui_layer_present = false;
    std::string ui_layer_canonical_json;
    std::size_t ui_layer_key_count = 0;
    std::vector<std::string> ui_layer_history_lines;
    std::vector<std::string> tab_order;
    bool layout_present = false;
    std::string layout_selected;
    std::vector<V1LayoutTab> layout_tabs;
    std::string selected_tab_raw;
    std::string text_scale_raw;
    bool hide_mode = true;
    bool hide_mode_present = false;
    std::vector<std::string> terminals;
    std::string restart_raw;
};

// ---- macOS launchd & Linux systemd service units ----

struct V1ServiceUnits {
    HostKind host = HostKind::Linux;
    bool server_unit_present = false;
    std::string server_unit_path;
    std::string server_unit_bytes;
    std::string server_unit_sha256;
    std::int64_t server_unit_mtime_ns = 0;
    std::uint64_t server_unit_ino = 0;
    bool macos_client_plist_present = false;
    std::string macos_client_plist_path;
    std::string macos_client_plist_bytes;
    std::string macos_client_plist_sha256;
    std::int64_t macos_client_plist_mtime_ns = 0;
    std::uint64_t macos_client_plist_ino = 0;
};

struct V1World {
    HostKind host = HostKind::Linux;
    std::string home_dir;
    std::string v1_server_dir;
    std::string v1_client_dir;
    std::uint64_t now_ms = 0;
    V1ChecksumManifest baseline_manifest;
    V1Registry registry;
    V1ServerSettings server_settings;
    V1DriverTable driver_table;
    std::vector<V1CreditEntry> credits;
    std::vector<V1HouseRecord> house_records;
    V1StoreState store;
    V1NotesState notes;
    std::vector<V1SecretFile> secrets;
    std::vector<V1AiArtifactManifest> ai_artifacts;
    V1SprintState sprint;
    V1ClientHomeState client;
    V1ServiceUnits services;
};

} // namespace nexus::app::migration
