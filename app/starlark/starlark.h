#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ffi.h"

namespace nexus::starlark {

struct ModuleSource {
    std::string name;
    std::string source;
};

struct EvalLimits {
    uint64_t max_steps = 100000;
    uint64_t max_ticks = 0;
    uint64_t max_duration_ms = 500;
    size_t max_heap_bytes = 16u * 1024u * 1024u;
    size_t max_callstack_depth = 64;
};

struct EvalStats {
    uint64_t steps = 0;
    uint64_t duration_us = 0;
};

struct CapabilitySet {
    bool store_get = true;
    bool store_txn = true;
    bool vault_secret_ref = true;
    bool job_request = true;
    bool trace_emit = true;
    bool config_pin = true;
    bool bus_access = true;
    bool host_grants = true;
    std::vector<std::string> denied_key_prefixes = {"__internal/", "system/"};
    std::vector<std::string> allowed_job_kinds;
};

struct RetentionStats {
    uint64_t dropped_audits = 0;
    uint64_t dropped_traces = 0;
    uint64_t dropped_jobs = 0;
    uint64_t audit_first_retained_seq = 0;
};

struct AuditEntry {
    uint64_t seq = 0;
    std::string capability;
    bool allowed = false;
    std::string summary;
};

struct TraceRecord {
    uint64_t seq = 0;
    std::string action;
    std::string fields_json;

    [[nodiscard]] std::string to_ndjson() const;
    [[nodiscard]] std::string to_tla_record() const;
};

struct JobSubmission {
    uint64_t seq = 0;
    std::string kind;
    std::string payload_json;
};

struct StarlarkCallContext {
    std::string caller_ai;
    bool in_sprint_verb = false;
};

class CapabilityHost {
public:
    using CallContext = StarlarkCallContext;
    // A host keeps nothing for store_get, store_txn, job_request and trace_emit: unless its dispatcher takes
    // the call (or, for trace_emit, a trace sink is set) it refuses them by name ("not wired in this host").
    // No script is told "committed" or "accepted" by a host that only wrote to its own memory.
    // InMemory is the one other choice, made at construction and never changed: the host itself is the
    // store, the job list and the trace (unit tests and harnesses with no engine; a dry-run sandbox is one too).
    struct InMemory {};
    explicit CapabilityHost(CapabilitySet policy = CapabilitySet{}, bool dry_run = false);
    explicit CapabilityHost(InMemory, CapabilitySet policy = CapabilitySet{});

    CapabilityHost(const CapabilityHost&) = delete;
    CapabilityHost& operator=(const CapabilityHost&) = delete;

    void set_policy(CapabilitySet policy);
    [[nodiscard]] CapabilitySet policy() const;
    [[nodiscard]] bool is_dry_run() const { return dry_run_; }
    [[nodiscard]] bool serves_from_memory() const { return memory_backed_; }

    void register_secret(std::string id, std::string scope, std::string raw_value);
    [[nodiscard]] std::optional<std::string> resolve_secret_for_host_only(const std::string& handle) const;

    void set_store_value(std::string key, std::string json_value);
    [[nodiscard]] std::optional<std::string> get_store_value(const std::string& key) const;

    void set_pin_value(std::string name, std::string json_value);
    [[nodiscard]] std::optional<std::string> get_pin_value(const std::string& name) const;



    using CustomDispatcher = std::function<bool(
        const std::string& capability,
        const std::string& args_json,
        std::string& out_json,
        bool& handled)>;

    using ContextualDispatcher = std::function<bool(
        const std::string& capability,
        const std::string& args_json,
        const CallContext& call_ctx,
        std::string& out_json,
        bool& handled)>;

    void set_trace_sink(std::function<void(const TraceRecord&)> sink);
    void set_custom_dispatcher(CustomDispatcher dispatcher);
    void set_contextual_dispatcher(ContextualDispatcher dispatcher);
    using ScrubFn = std::function<std::string(std::string_view)>;
    void set_scrubber(ScrubFn fn);

    [[nodiscard]] bool dispatch(
        const std::string& capability,
        const std::string& args_json,
        std::string& out,
        const CallContext& call_ctx = CallContext{});
    void reset_dry_run_state();
    [[nodiscard]] std::unique_ptr<CapabilityHost> make_dry_run_sandbox() const;

    [[nodiscard]] std::vector<AuditEntry> audit_log(
        uint64_t* out_dropped = nullptr,
        uint64_t* out_first_retained_seq = nullptr) const;
    [[nodiscard]] std::vector<TraceRecord> trace_records() const;
    [[nodiscard]] std::string trace_ndjson() const;
    [[nodiscard]] std::vector<JobSubmission> jobs() const;
    [[nodiscard]] size_t audit_count() const;
    [[nodiscard]] RetentionStats retention_stats() const;
    [[nodiscard]] uint64_t dropped_audits() const;
    [[nodiscard]] uint64_t dropped_traces() const;
    [[nodiscard]] uint64_t dropped_jobs() const;

    static constexpr size_t kMaxAuditEntries = 4096;
    static constexpr size_t kMaxTraceRecords = 4096;
    static constexpr size_t kMaxJobSubmissions = 4096;
    static constexpr size_t kMaxSecretHandles = 1024;

private:
    struct SecretSlot {
        std::string scope;
        std::string raw_value;
    };

    [[nodiscard]] bool validate_key_locked(const std::string& key, std::string& err) const;
    void record_audit_locked(const std::string& cap, bool allowed, const std::string& summary);

    mutable std::mutex mu_;
    CapabilitySet policy_;
    bool dry_run_ = false;
    const bool memory_backed_;
    uint64_t seq_ = 0;
    uint64_t secret_seq_ = 0;
    uint64_t job_seq_ = 0;
    uint64_t trace_seq_ = 0;
    uint64_t dropped_audits_ = 0;
    uint64_t dropped_traces_ = 0;
    uint64_t dropped_jobs_ = 0;
    std::map<std::string, std::string> kv_;
    std::map<std::string, SecretSlot> secrets_;
    std::unordered_map<std::string, std::string> secret_handles_;
    std::deque<std::string> secret_handle_order_;
    std::map<std::string, std::string> pins_;
    std::deque<JobSubmission> jobs_;
    std::deque<TraceRecord> traces_;
    std::deque<AuditEntry> audits_;
    std::function<void(const TraceRecord&)> trace_sink_;
    CustomDispatcher custom_dispatcher_;
    ContextualDispatcher contextual_dispatcher_;
    ScrubFn scrubber_;
};

class CompiledBundle {
public:
    CompiledBundle(
        NexusA13Bundle* raw,
        uint64_t generation,
        size_t module_count,
        size_t test_count,
        std::string schemas_json,
        std::string pins_json);
    ~CompiledBundle();

    CompiledBundle(const CompiledBundle&) = delete;
    CompiledBundle& operator=(const CompiledBundle&) = delete;

    [[nodiscard]] const NexusA13Bundle* raw() const { return raw_; }
    [[nodiscard]] uint64_t generation() const { return generation_; }
    [[nodiscard]] size_t module_count() const { return module_count_; }
    [[nodiscard]] size_t test_count() const { return test_count_; }
    [[nodiscard]] size_t frozen_heap_bytes() const;
    [[nodiscard]] const std::string& schemas_json() const { return schemas_json_; }
    [[nodiscard]] const std::string& pins_json() const { return pins_json_; }

private:
    NexusA13Bundle* raw_ = nullptr;
    uint64_t generation_ = 0;
    size_t module_count_ = 0;
    size_t test_count_ = 0;
    std::string schemas_json_;
    std::string pins_json_;
};

struct [[nodiscard]] ReloadResult {
    bool ok = false;
    uint64_t generation = 0;
    size_t module_count = 0;
    size_t test_count = 0;
    uint64_t compile_duration_us = 0;
    std::string error;
};

// A reload made ready away from its caller: the script tree was read and, when its content is neither the
// bundle in force nor the tree last refused, compiled. Making one ready changes nothing a reader can see.
// StarlarkHost::publish_prepared installs it in one step. One dropped unpublished frees its bundle.
class PreparedReload {
public:
    enum class Outcome : uint8_t {
        none = 0,      // nothing was prepared; publishing it changes nothing
        unchanged = 1, // the tree is the bundle in force
        compiled = 2,  // a new bundle is ready to take the place of the one in force
        failed = 3,    // the tree could not be read, or did not compile; error() says why
        rejected = 4,  // the tree is the one already refused; it was not compiled again
    };

    PreparedReload();
    PreparedReload(PreparedReload&&) noexcept;
    PreparedReload& operator=(PreparedReload&&) noexcept;
    PreparedReload(const PreparedReload&) = delete;
    PreparedReload& operator=(const PreparedReload&) = delete;
    ~PreparedReload();

    [[nodiscard]] Outcome outcome() const { return outcome_; }
    [[nodiscard]] const std::string& error() const { return error_; }
    // The generation in force when this was prepared (0: none). publish_prepared refuses any other.
    [[nodiscard]] uint64_t base_generation() const { return base_generation_; }
    [[nodiscard]] uint64_t compile_duration_us() const { return compile_duration_us_; }

private:
    friend class StarlarkHost;
    struct BundleFree {
        void operator()(NexusA13Bundle* raw) const;
    };

    Outcome outcome_ = Outcome::none;
    uint64_t base_generation_ = 0;
    // The host's reload count when this was prepared: any reload or load since makes it stale.
    uint64_t base_seq_ = 0;
    std::unique_ptr<NexusA13Bundle, BundleFree> raw_;
    size_t module_count_ = 0;
    size_t test_count_ = 0;
    std::string schemas_json_;
    std::string pins_json_;
    std::string error_;
    uint64_t compile_duration_us_ = 0;
    // What the tree looked like, for the host's "seen this tree before" memory (set at publish).
    bool has_stat_stamp_ = false;
    std::string stat_stamp_;
    bool has_digest_ = false;
    std::string digest_;
    EvalLimits limits_;
    std::vector<ModuleSource> sources_;  // the tree a compiled bundle was made from
};

struct [[nodiscard]] CallResult {
    bool ok = false;
    std::string result_json;
    std::string error;
    EvalStats stats;
};

struct UiEvalResult {
    bool ok = false;
    std::string error;
    std::string err_module;
    uint32_t err_line = 0;
    uint32_t err_col = 0;
    EvalStats stats;
};

class StarlarkHost {
public:
    explicit StarlarkHost(CapabilityHost& host, EvalLimits default_limits = EvalLimits{});

    StarlarkHost(const StarlarkHost&) = delete;
    StarlarkHost& operator=(const StarlarkHost&) = delete;

    [[nodiscard]] ReloadResult load_modules(
        const std::vector<ModuleSource>& modules,
        std::optional<EvalLimits> compile_limits = std::nullopt);

    [[nodiscard]] ReloadResult load_from_directory(
        const std::string& dir_path,
        const std::vector<std::string>& prelude_dirs = {},
        std::optional<EvalLimits> compile_limits = std::nullopt);

    // out_sources, when given, receives the sources of the tree that went live (filled only on ok).
    [[nodiscard]] ReloadResult load_game_tree(
        const std::string& repo_root,
        std::optional<EvalLimits> compile_limits = std::nullopt,
        std::vector<ModuleSource>* out_sources = nullptr);

    // out_sources, when given, receives the sources of a new bundle that went live (filled only when the
    // answer is ok and *out_changed is true).
    [[nodiscard]] ReloadResult reload_game_tree_if_changed(
        const std::string& repo_root,
        bool* out_changed = nullptr,
        std::optional<EvalLimits> compile_limits = std::nullopt,
        std::vector<ModuleSource>* out_sources = nullptr);

    // Starts on kept sources after load_game_tree refused the tree on disk (roadmap 3.4): the kept bundle is
    // compiled and checked under the game tree's limits and goes live. The refusal of the tree on disk stands:
    // its error stays last_error() (also when the kept bundle is refused), and that same tree is not compiled again
    // until it changes.
    // provisional: the bundle is a floor, not what this tree last ran (the packaged scripts): it is no base for schema
    // and pin evolution, so the next bundle loaded is judged as a first load.
    [[nodiscard]] ReloadResult load_kept_game_tree(
        const std::vector<ModuleSource>& modules,
        std::optional<EvalLimits> compile_limits = std::nullopt,
        bool provisional = false);

    [[nodiscard]] ReloadResult reload_if_changed(
        const std::string& dir_path,
        const std::vector<std::string>& prelude_dirs = {},
        bool* out_changed = nullptr,
        std::optional<EvalLimits> compile_limits = std::nullopt);

    // reload_game_tree_if_changed in two halves, so the slow half can run away from the caller's loop.
    //
    // prepare_game_tree_reload: stats and reads the tree and compiles it when its content changed. Changes
    // nothing a reader can see: every call is still served by the bundle in force. Safe on any thread; one
    // at a time (a second one waits for the first).
    [[nodiscard]] PreparedReload prepare_game_tree_reload(
        const std::string& repo_root,
        std::optional<EvalLimits> compile_limits = std::nullopt);

    // publish_prepared: installs what was prepared, in one step: a compiled bundle becomes the bundle in
    // force; a failure records its error and leaves the bundle in force as it was. A reload prepared before
    // another load or reload of this host is refused: *out_stale is set and nothing changes. out_sources, when given,
    // receives the sources of a new bundle that went live (filled only when *out_changed is true).
    [[nodiscard]] ReloadResult publish_prepared(
        PreparedReload&& prepared,
        bool* out_changed = nullptr,
        bool* out_stale = nullptr,
        std::vector<ModuleSource>* out_sources = nullptr);

    // Stats only (no file is read, nothing is compiled): true when a reload of repo_root would do
    // something: the tree differs from the bundle in force and from the tree last refused, or the error
    // recorded is not the one such a reload would report. Never waits: false while a reload is running.
    [[nodiscard]] bool game_tree_needs_reload(
        const std::string& repo_root,
        std::optional<EvalLimits> compile_limits = std::nullopt) const;

    [[nodiscard]] CallResult call(
        const std::string& module_name,
        const std::string& fn_name,
        const std::string& args_json = "[]",
        std::optional<EvalLimits> limits = std::nullopt,
        const CapabilityHost::CallContext& call_ctx = CapabilityHost::CallContext{}) const;

    [[nodiscard]] bool call_into(
        std::string_view module_name,
        std::string_view fn_name,
        std::string_view args_json,
        std::string& out_result_json,
        std::string& out_error,
        EvalStats* out_stats = nullptr,
        std::optional<EvalLimits> limits = std::nullopt,
        const CapabilityHost::CallContext& call_ctx = CapabilityHost::CallContext{}) const;

    [[nodiscard]] CallResult call_exported(
        const std::string& module_name,
        const std::string& fn_name,
        const std::string& args_json = "[]",
        std::optional<EvalLimits> limits = std::nullopt,
        const CapabilityHost::CallContext& call_ctx = CapabilityHost::CallContext{}) const;

    [[nodiscard]] bool call_exported_into(
        std::string_view module_name,
        std::string_view fn_name,
        std::string_view args_json,
        std::string& out_result_json,
        std::string& out_error,
        EvalStats* out_stats = nullptr,
        std::optional<EvalLimits> limits = std::nullopt,
        const CapabilityHost::CallContext& call_ctx = CapabilityHost::CallContext{}) const;

    [[nodiscard]] UiEvalResult eval_ui(
        const std::string& module_name,
        const std::string& fn_name,
        const std::string& ctx_json,
        std::vector<uint8_t>& out_arena_bytes,
        std::optional<EvalLimits> limits = std::nullopt) const;

    [[nodiscard]] std::shared_ptr<const CompiledBundle> live_bundle() const;
    [[nodiscard]] bool has_live() const;
    [[nodiscard]] uint64_t live_generation() const;
    [[nodiscard]] std::string last_error() const;

    // Tests only: every compile throws, as one that runs out of memory would.
    void set_compile_fault_for_test(bool on) { compile_fault_for_test_.store(on, std::memory_order_relaxed); }

private:
    // Caller holds reload_mu_ and has matched the current live bundle.
    [[nodiscard]] ReloadResult unchanged_reload(bool* out_changed);

    // Caller must hold reload_mu_.
    [[nodiscard]] ReloadResult load_modules_locked(
        const std::vector<ModuleSource>& modules,
        std::optional<EvalLimits> compile_limits);

    // The halves of load_modules_locked. Caller must hold reload_mu_.
    // compile_candidate_locked changes nothing; its outcome is compiled or failed.
    [[nodiscard]] PreparedReload compile_candidate_locked(
        const std::vector<ModuleSource>& modules,
        std::optional<EvalLimits> compile_limits) const;
    [[nodiscard]] ReloadResult install_candidate_locked(PreparedReload&& candidate);

    // The halves of reload_game_tree_if_changed. Caller must hold reload_mu_.
    [[nodiscard]] PreparedReload prepare_game_tree_locked(
        const std::string& repo_root,
        std::optional<EvalLimits> compile_limits) const;
    [[nodiscard]] ReloadResult publish_prepared_locked(
        PreparedReload&& prepared,
        bool* out_changed,
        bool* out_stale,
        std::vector<ModuleSource>* out_sources);

    CapabilityHost& host_;
    EvalLimits default_limits_;

    mutable std::mutex reload_mu_;
    mutable std::mutex live_mu_;
    std::shared_ptr<const CompiledBundle> live_;
    uint64_t next_generation_ = 1;
    // Counts the loads and reloads that changed (or could change) what follows; guarded by reload_mu_.
    uint64_t reload_seq_ = 0;
    std::atomic<bool> compile_fault_for_test_{false};
    std::string last_error_;
    std::optional<std::string> last_loaded_digest_;
    std::optional<std::string> last_loaded_stat_stamp_;
    struct RejectedGameTree {
        std::string stat_stamp;
        std::string digest;
        EvalLimits limits;
        std::string error;
    };
    std::optional<RejectedGameTree> rejected_game_tree_;
    bool live_is_provisional_ = false;
};

} // namespace nexus::starlark
