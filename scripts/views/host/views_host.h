#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "ffi.h"
#include "json_lite.h"

namespace nexus::views {

struct ModuleSource {
    std::string name;
    std::string source;
};

struct EvalLimits {
    uint64_t max_steps = 500000;
    uint64_t max_ticks = 0;
    uint64_t max_duration_ms = 2000;
    size_t max_heap_bytes = 16u * 1024u * 1024u;
    size_t max_callstack_depth = 64;
};

struct EvalStats {
    uint64_t steps = 0;
    uint64_t duration_us = 0;
};

struct StreamMockState {
    std::string base_sha;
    std::map<std::string, std::set<std::string>> branch_heads;
    std::map<std::pair<std::string, std::string>, std::vector<std::string>> diffs;
    std::map<std::pair<std::string, std::string>, std::vector<std::pair<std::string, std::string>>> authors;
    std::map<std::pair<std::string, std::string>, std::pair<bool, std::string>> gates;
    bool force_conflict = false;
};

class CapabilityHost {
public:
    explicit CapabilityHost(bool dry_run = false);

    CapabilityHost(const CapabilityHost&) = delete;
    CapabilityHost& operator=(const CapabilityHost&) = delete;

    bool is_dry_run() const { return dry_run_; }

    void reset_all();
    void reset_dry_run_state();

    void set_store_value(const std::string& key, const detail::JsonValue& val, uint64_t version = 1);
    std::vector<std::pair<std::string, std::pair<uint64_t, detail::JsonValue>>> store_prefix_snapshot(
        const std::string& prefix) const;

    bool dispatch(const std::string& capability, const std::string& args_json, std::string& out);
    std::vector<detail::JsonValue> traces() const;

    // Tests only: every later call of `capability` answers `ok` with `out` in place of this host's own answer (a
    // host that refuses, or answers what it should not), and keeps the arguments it was called with.
    void answer_for_test(const std::string& capability, bool ok, const std::string& out);
    std::string last_args_for_test(const std::string& capability) const;

private:
    bool dry_run_ = false;
    mutable std::mutex mu_;
    std::map<std::string, std::pair<uint64_t, detail::JsonValue>> records_;
    std::deque<std::string> injected_conflicts_;
    std::map<std::string, StreamMockState> streams_;
    int64_t now_ms_ = 0;
    std::map<std::string, std::string> reserves_;
    std::map<std::string, std::string> sessions_;
    std::string caller_ = "emma";
    std::map<std::string, std::set<std::string>> grants_{{"emma", {"admin"}}};
    std::vector<detail::JsonValue> messages_;
    std::vector<detail::JsonValue> traces_;
    std::map<std::string, std::pair<bool, std::string>> forced_answers_;
    std::map<std::string, std::string> forced_args_;
};

class CompiledBundle {
public:
    CompiledBundle(NexusViewsBundle* raw, size_t module_count, size_t test_count);
    ~CompiledBundle();

    CompiledBundle(const CompiledBundle&) = delete;
    CompiledBundle& operator=(const CompiledBundle&) = delete;

    const NexusViewsBundle* raw() const { return raw_; }
    size_t module_count() const { return module_count_; }
    size_t test_count() const { return test_count_; }

private:
    NexusViewsBundle* raw_ = nullptr;
    size_t module_count_ = 0;
    size_t test_count_ = 0;
};

struct EphemeralWidgetState {
    double scroll_offset = 0.0;
    std::string filter_text;
    std::string selected_id;
    std::string focus_key;
    uint64_t generation = 0;
};

struct LiveSnapshot {
    uint64_t generation = 0;
    std::shared_ptr<const CompiledBundle> bundle;
    std::vector<std::string> known_keys;
    detail::JsonValue resolved_theme;
    detail::JsonValue ui_layer;
};

struct CompileReport {
    bool ok = false;
    uint64_t generation = 0;
    size_t module_count = 0;
    size_t test_count = 0;
    uint64_t compile_us = 0;
    // The Starlark steps this load took: every module's top level and self-tests, the theme's resolution and the
    // surface smoke builds with their validation. Deterministic for the same sources: a count of work, not of time.
    uint64_t steps = 0;
    std::vector<std::string> known_keys;
    std::string error;
};

struct CallOutcome {
    bool ok = false;
    std::string result_json;
    std::string error;
    EvalStats stats;
    uint64_t generation = 0;
};

struct LayerOpOutcome {
    bool ok = false;
    std::string error;
    detail::JsonValue layer;
    detail::JsonValue resolved_theme;
    uint64_t generation = 0;
};

class ViewsHost {
public:
    ViewsHost();

    CapabilityHost& capabilities() { return live_caps_; }
    const CapabilityHost& capabilities() const { return live_caps_; }

    CompileReport load_from_sources(
        const std::vector<ModuleSource>& modules,
        EvalLimits limits = EvalLimits{},
        bool run_surface_smoke = true);

    CompileReport load_from_directory(
        const std::string& repo_root,
        bool include_sprint = true,
        const std::vector<std::string>& extra_rel_paths = {},
        EvalLimits limits = EvalLimits{});

    CompileReport reload_if_changed(
        const std::string& repo_root,
        bool include_sprint = true,
        bool* did_reload = nullptr,
        const std::vector<std::string>& extra_rel_paths = {},
        EvalLimits limits = EvalLimits{});

    std::shared_ptr<const LiveSnapshot> snapshot() const;
    uint64_t live_generation() const;
    uint64_t rejected_reloads() const;
    std::string last_error() const;

    CallOutcome call(
        const std::string& module_name,
        const std::string& fn_name,
        const std::string& args_json = "[]",
        EvalLimits limits = EvalLimits{}) const;

    CallOutcome call_snapshot(
        const LiveSnapshot& snap,
        const std::string& module_name,
        const std::string& fn_name,
        const std::string& args_json = "[]",
        EvalLimits limits = EvalLimits{}) const;

    LayerOpOutcome apply_ui_layer_op(
        const std::string& op,
        const std::string& key,
        const detail::JsonValue& value = detail::JsonValue(nullptr),
        const std::string& actor = "user",
        const std::string& reason = "",
        int64_t now_ms = 0,
        EvalLimits limits = EvalLimits{});

    void set_ephemeral(const std::string& key, EphemeralWidgetState state);
    bool get_ephemeral(const std::string& key, EphemeralWidgetState& out) const;
    std::vector<std::string> ephemeral_keys() const;

    static std::vector<std::string> default_module_paths(
        bool include_sprint,
        const std::vector<std::string>& extra_rel_paths = {});

private:
    mutable std::mutex write_mu_;
    mutable std::mutex mu_;
    CapabilityHost live_caps_;
    std::shared_ptr<const LiveSnapshot> live_;
    detail::JsonValue ui_layer_;
    detail::JsonValue ui_history_;
    std::map<std::string, EphemeralWidgetState> ephemeral_;
    uint64_t generation_ = 0;
    uint64_t rejected_reloads_ = 0;
    std::string last_error_;
    std::string last_digest_;
};

} // namespace nexus::views
