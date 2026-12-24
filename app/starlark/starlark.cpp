#include "starlark.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <sstream>
#include <stdexcept>

#include "json_lite.h"

namespace nexus::starlark {

namespace {

std::string take_owned_str(NexusA13OwnedStr owned) {
    if (!owned.ptr) {
        return {};
    }
    std::string out(owned.ptr, owned.len);
    nexus_a13_string_free(owned.ptr);
    return out;
}

NexusA13EvalLimits to_ffi_limits(const EvalLimits& l) {
    NexusA13EvalLimits out{};
    out.max_steps = l.max_steps;
    out.max_ticks = l.max_ticks;
    out.max_duration_ms = l.max_duration_ms;
    out.max_heap_bytes = l.max_heap_bytes;
    out.max_callstack_depth = l.max_callstack_depth;
    return out;
}

// The limits a game tree is compiled and checked under when the caller names none.
EvalLimits game_tree_compile_limits() {
    return EvalLimits{2000000, 0, 5000, 32u * 1024u * 1024u, 96};
}

bool same_compile_limits(const EvalLimits& lhs, const EvalLimits& rhs) {
    return lhs.max_steps == rhs.max_steps && lhs.max_ticks == rhs.max_ticks &&
           lhs.max_duration_ms == rhs.max_duration_ms && lhs.max_heap_bytes == rhs.max_heap_bytes &&
           lhs.max_callstack_depth == rhs.max_callstack_depth;
}

uint64_t fnv1a_64(const std::string& s) {
    uint64_t h = 14695981039346656037ULL;
    for (char raw_c : s) {
        const auto c = static_cast<unsigned char>(raw_c);
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

std::string format_handle(uint64_t seq, const std::string& id) {
    char buf[32];
    uint32_t tag = static_cast<uint32_t>(fnv1a_64(id) & 0xffffffffu);
    std::snprintf(buf, sizeof(buf), "sec_%llu_%08x", static_cast<unsigned long long>(seq), tag);
    return std::string(buf);
}

bool contains_secret_ref_handles(
    const detail::JsonValue& v,
    const std::unordered_map<std::string, std::string>& handles,
    std::string& bad_handle) {
    if (const auto* arr = v.as_array()) {
        for (const auto& elem : *arr) {
            if (!contains_secret_ref_handles(elem, handles, bad_handle)) {
                return false;
            }
        }
        return true;
    }
    if (const auto* obj = v.as_object()) {
        auto it = obj->find("$secret_ref");
        if (it != obj->end()) {
            const auto* h = it->second.as_string();
            if (!h || handles.find(*h) == handles.end()) {
                bad_handle = h ? *h : "<non-string>";
                return false;
            }
        }
        for (const auto& kv : *obj) {
            if (!contains_secret_ref_handles(kv.second, handles, bad_handle)) {
                return false;
            }
        }
    }
    return true;
}

std::string json_to_tla_literal(const detail::JsonValue& v) {
    if (v.is_null()) {
        return "\"null\"";
    }
    if (const auto* b = std::get_if<bool>(&v.data)) {
        return *b ? "TRUE" : "FALSE";
    }
    if (const auto* i = std::get_if<int64_t>(&v.data)) {
        return std::to_string(*i);
    }
    if (const auto* u = std::get_if<uint64_t>(&v.data)) {
        return std::to_string(*u);
    }
    if (const auto* d = std::get_if<double>(&v.data)) {
        return std::to_string(static_cast<int64_t>(*d));
    }
    if (const auto* s = v.as_string()) {
        return detail::json_escape(*s);
    }
    if (const auto* a = v.as_array()) {
        std::string out = "<<";
        for (size_t idx = 0; idx < a->size(); ++idx) {
            if (idx > 0) out += ", ";
            out += json_to_tla_literal((*a)[idx]);
        }
        out += ">>";
        return out;
    }
    if (const auto* o = v.as_object()) {
        if (o->empty()) {
            return "[x \\in {} |-> 0]";
        }
        std::string out = "[";
        bool first = true;
        for (const auto& kv : *o) {
            if (!first) out += ", ";
            first = false;
            out += kv.first + " |-> " + json_to_tla_literal(kv.second);
        }
        out += "]";
        return out;
    }
    return "\"null\"";
}

struct HostCallScope {
    CapabilityHost* host = nullptr;
    CapabilityHost::CallContext call_ctx{};
};

extern "C" void host_invoke_trampoline(
    void* host_ctx,
    const char* cap_ptr,
    size_t cap_len,
    const char* args_json_ptr,
    size_t args_json_len,
    NexusA13RespBuf* resp) {
    try {
        auto* scope = static_cast<HostCallScope*>(host_ctx);
        if (!scope || !scope->host || !cap_ptr) {
            const std::string err = "null host context";
            nexus_a13_resp_set(resp, err.data(), err.size(), 0);
            return;
        }
        std::string cap(cap_ptr, cap_len);
        std::string args = args_json_ptr ? std::string(args_json_ptr, args_json_len) : "{}";
        std::string out;
        bool ok = scope->host->dispatch(cap, args, out, scope->call_ctx);
        nexus_a13_resp_set(resp, out.data(), out.size(), ok ? 1 : 0);
    } catch (const std::exception& ex) {
        std::string msg = std::string("host exception: ") + ex.what();
        nexus_a13_resp_set(resp, msg.data(), msg.size(), 0);
    } catch (...) {
        const std::string msg = "unknown host exception";
        nexus_a13_resp_set(resp, msg.data(), msg.size(), 0);
    }
}

extern "C" void host_test_reset_trampoline(void* host_ctx) {
    auto* scope = static_cast<HostCallScope*>(host_ctx);
    if (!scope || !scope->host) {
        return;
    }
    try {
        scope->host->reset_dry_run_state();
    } catch (...) {
    }
}

bool read_file_exact(const std::filesystem::path& path, std::string& out, std::string& err) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        err = "unable to open file: " + path.string();
        return false;
    }
    char buffer[8192];
    out.clear();
    while (ifs.read(buffer, sizeof(buffer))) {
        out.append(buffer, sizeof(buffer));
    }
    if (ifs.bad() || !ifs.eof()) {
        err = "unable to read file: " + path.string();
        return false;
    }
    out.append(buffer, static_cast<std::size_t>(ifs.gcount()));
    return true;
}

bool collect_star_files(
    const std::filesystem::path& dir,
    std::vector<std::filesystem::path>& files,
    std::string& err) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::directory_iterator it(dir, ec);
    const fs::directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
        const auto& path = it->path();
        const std::string name = path.filename().string();
        if (name.empty() || name[0] == '.' || path.extension() != ".star") {
            continue;
        }
        if (it->is_regular_file(ec)) {
            files.push_back(path);
        } else if (ec) {
            err = "failed to inspect Starlark file " + path.string() + ": " + ec.message();
            return false;
        }
    }
    if (ec) {
        err = "failed reading directory " + dir.string() + ": " + ec.message();
        return false;
    }
    return true;
}

bool inspect_script_directory(
    const std::filesystem::path& path, bool allow_missing, bool& exists, std::string& error) {
    namespace fs = std::filesystem;
    std::error_code ec;
    auto status = fs::symlink_status(path, ec);
    if (allow_missing && status.type() == fs::file_type::not_found) {
        exists = false;
        return true;
    }
    if (fs::is_symlink(status)) {
        status = fs::status(path, ec);
    }
    exists = fs::is_directory(status);
    if (exists) {
        return true;
    }
    if (status.type() == fs::file_type::not_found) {
        error = "directory does not exist: " + path.string();
    } else if (ec) {
        error = "failed to inspect scripts directory " + path.string() + ": " + ec.message();
    } else {
        error = "not a directory: " + path.string();
    }
    return false;
}

bool collect_modules_from_dirs(
    const std::string& dir_path,
    const std::vector<std::string>& prelude_dirs,
    std::vector<ModuleSource>& out_modules,
    std::string& out_digest,
    std::string& err) {
    out_modules.clear();
    std::vector<std::string> dirs = prelude_dirs;
    if (!dir_path.empty()) {
        dirs.push_back(dir_path);
    }

    std::map<std::string, std::string> by_name;
    for (const auto& dir : dirs) {
        if (dir.empty()) {
            continue;
        }
        std::filesystem::path dp(dir);
        bool exists = false;
        if (!inspect_script_directory(dp, false, exists, err)) {
            return false;
        }
        std::vector<std::filesystem::path> files;
        if (!collect_star_files(dp, files, err)) {
            return false;
        }
        std::sort(files.begin(), files.end());
        for (const auto& p : files) {
            std::string name = p.filename().string();
            std::string src;
            if (!read_file_exact(p, src, err)) {
                return false;
            }
            by_name[name] = std::move(src);
        }
    }

    std::string digest_acc;
    for (auto& kv : by_name) {
        digest_acc += kv.first;
        digest_acc.push_back('\0');
        digest_acc += kv.second;
        digest_acc.push_back('\0');
        out_modules.push_back(ModuleSource{kv.first, std::move(kv.second)});
    }
    out_digest = std::move(digest_acc);
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// TraceRecord
// ---------------------------------------------------------------------------

std::string TraceRecord::to_ndjson() const {
    return "{\"seq\":" + std::to_string(seq) + ",\"action\":" + detail::json_escape(action) +
           ",\"fields\":" + fields_json + "}";
}

std::string TraceRecord::to_tla_record() const {
    detail::JsonValue parsed;
    std::string err;
    std::string extra;
    if (detail::parse_json(fields_json, parsed, err)) {
        if (const auto* obj = parsed.as_object()) {
            for (const auto& kv : *obj) {
                extra += ", " + kv.first + " |-> " + json_to_tla_literal(kv.second);
            }
        }
    }
    return "[seq |-> " + std::to_string(seq) + ", op |-> " + detail::json_escape(action) + extra +
           "]";
}

// ---------------------------------------------------------------------------
// CapabilityHost
// ---------------------------------------------------------------------------

CapabilityHost::CapabilityHost(CapabilitySet policy, bool dry_run)
    : policy_(std::move(policy)), dry_run_(dry_run), memory_backed_(dry_run) {}

CapabilityHost::CapabilityHost(InMemory, CapabilitySet policy)
    : policy_(std::move(policy)), dry_run_(false), memory_backed_(true) {}

void CapabilityHost::set_policy(CapabilitySet policy) {
    std::lock_guard<std::mutex> lock(mu_);
    policy_ = std::move(policy);
}

CapabilitySet CapabilityHost::policy() const {
    std::lock_guard<std::mutex> lock(mu_);
    return policy_;
}

void CapabilityHost::register_secret(std::string id, std::string scope, std::string raw_value) {
    std::lock_guard<std::mutex> lock(mu_);
    secrets_[std::move(id)] = SecretSlot{std::move(scope), std::move(raw_value)};
}

std::optional<std::string> CapabilityHost::resolve_secret_for_host_only(
    const std::string& handle) const {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = secret_handles_.find(handle);
    if (it == secret_handles_.end()) {
        return std::nullopt;
    }
    auto sec = secrets_.find(it->second);
    if (sec == secrets_.end()) {
        return std::nullopt;
    }
    return sec->second.raw_value;
}

void CapabilityHost::set_store_value(std::string key, std::string json_value) {
    std::lock_guard<std::mutex> lock(mu_);
    kv_[std::move(key)] = std::move(json_value);
}

std::optional<std::string> CapabilityHost::get_store_value(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = kv_.find(key);
    if (it == kv_.end()) {
        return std::nullopt;
    }
    return it->second;
}

void CapabilityHost::set_pin_value(std::string name, std::string json_value) {
    std::lock_guard<std::mutex> lock(mu_);
    pins_[std::move(name)] = std::move(json_value);
}

std::optional<std::string> CapabilityHost::get_pin_value(const std::string& name) const {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = pins_.find(name);
    if (it == pins_.end()) {
        return std::nullopt;
    }
    return it->second;
}

void CapabilityHost::set_trace_sink(std::function<void(const TraceRecord&)> sink) {
    std::lock_guard<std::mutex> lock(mu_);
    trace_sink_ = std::move(sink);
}

void CapabilityHost::set_custom_dispatcher(CustomDispatcher dispatcher) {
    std::lock_guard<std::mutex> lock(mu_);
    custom_dispatcher_ = std::move(dispatcher);
    contextual_dispatcher_ = nullptr;
}

void CapabilityHost::set_contextual_dispatcher(ContextualDispatcher dispatcher) {
    std::lock_guard<std::mutex> lock(mu_);
    contextual_dispatcher_ = std::move(dispatcher);
    custom_dispatcher_ = nullptr;
}

void CapabilityHost::set_scrubber(ScrubFn fn) {
    std::lock_guard<std::mutex> lock(mu_);
    scrubber_ = std::move(fn);
}

bool CapabilityHost::validate_key_locked(const std::string& key, std::string& err) const {
    if (key.empty() || key.size() > 256) {
        err = "store key must be 1..256 bytes";
        return false;
    }
    if (key.find("..") != std::string::npos || key.find('\0') != std::string::npos) {
        err = "store key contains forbidden path segment";
        return false;
    }
    for (const auto& prefix : policy_.denied_key_prefixes) {
        if (!prefix.empty() && key.compare(0, prefix.size(), prefix) == 0) {
            err = "store key prefix '" + prefix + "' is denied by host policy";
            return false;
        }
    }
    return true;
}

void CapabilityHost::record_audit_locked(
    const std::string& cap, bool allowed, const std::string& summary) {
    ++seq_;
    if (audits_.size() >= kMaxAuditEntries) {
        audits_.pop_front();
        ++dropped_audits_;
        if (dropped_audits_ == 1 || (dropped_audits_ % kMaxAuditEntries) == 0) {
            const uint64_t first_seq = audits_.empty() ? seq_ : audits_.front().seq;
            std::fprintf(stderr,
                         "nexus starlark: CapabilityHost audit_log evicted oldest entries "
                         "(dropped=%llu, cap=%zu, first_retained_seq=%llu)\n",
                         static_cast<unsigned long long>(dropped_audits_),
                         kMaxAuditEntries,
                         static_cast<unsigned long long>(first_seq));
        }
    }
    audits_.push_back(AuditEntry{seq_, cap, allowed, scrubber_ ? scrubber_(summary) : summary});
}

bool CapabilityHost::dispatch(
    const std::string& capability,
    const std::string& args_json,
    std::string& out,
    const CallContext& call_ctx) {
    detail::JsonValue args;
    std::string parse_err;
    if (!detail::parse_json(args_json, args, parse_err)) {
        std::lock_guard<std::mutex> lock(mu_);
        out = "invalid capability arguments JSON: " + parse_err;
        record_audit_locked(capability, false, out);
        return false;
    }
    const auto* args_obj = args.as_object();
    if (!args_obj) {
        std::lock_guard<std::mutex> lock(mu_);
        out = "capability arguments must be a JSON object";
        record_audit_locked(capability, false, out);
        return false;
    }

    std::function<void(const TraceRecord&)> sink_copy;
    TraceRecord emitted{};
    bool emit_sink = false;

    CustomDispatcher custom_copy;
    ContextualDispatcher contextual_copy;
    {
        std::lock_guard<std::mutex> lock(mu_);
        // Strict default-deny CapabilitySet allowlist enforced BEFORE custom_dispatcher_ runs:
        // every permitted capability maps to a policy flag, real engine payload fields are validated,
        // and test-only mutation hooks or unlisted names are refused and audited (game.md H2).
        auto deny = [&](std::string msg) -> bool {
            out = std::move(msg);
            record_audit_locked(capability, false, out);
            return false;
        };
        auto check_key_str = [&](const std::string& val, bool allow_empty) -> bool {
            if (allow_empty && val.empty()) return true;
            std::string kerr;
            if (!validate_key_locked(val, kerr)) {
                out = std::move(kerr);
                record_audit_locked(capability, false, out);
                return false;
            }
            return true;
        };
        auto check_key_field = [&](const detail::JsonObject& obj, const char* field, bool allow_empty) -> bool {
            auto it = obj.find(field);
            if (it == obj.end()) return true;
            const std::string* val = it->second.as_string();
            return val ? check_key_str(*val, allow_empty) : true;
        };
        auto check_kind_name = [&](const detail::JsonObject& obj, bool require_name) -> bool {
            auto kit = obj.find("kind");
            auto nit = obj.find("name");
            const std::string* kind = (kit != obj.end()) ? kit->second.as_string() : nullptr;
            const std::string* name = (nit != obj.end()) ? nit->second.as_string() : nullptr;
            if (!kind) {
                return deny(capability + " requires string 'kind'");
            }
            if (!check_key_str(*kind, false)) return false;
            if (!check_key_str(*kind + "/", false)) return false;
            if (require_name) {
                if (!name) {
                    return deny(capability + " requires string 'name'");
                }
                if (!check_key_str(*name, false)) return false;
                if (!check_key_str(*kind + "/" + *name, false)) return false;
            } else if (nit != obj.end()) {
                if (!name) {
                    return deny(capability + " 'name' must be a string");
                }
                if (!check_key_str(*name, true)) return false;
                if (!name->empty() && !check_key_str(*kind + "/" + *name, false)) return false;
            }
            return true;
        };

        if (capability == "store_get" || capability == "sprint_store_get") {
            if (!policy_.store_get) return deny("capability '" + capability + "' is disabled");
            if (!check_key_field(*args_obj, "key", false)) return false;
        } else if (capability == "sprint_store_prefix") {
            if (!policy_.store_get) return deny("capability 'sprint_store_prefix' is disabled");
            if (!check_key_field(*args_obj, "prefix", true)) return false;
        } else if (capability == "host_store_get") {
            if (!policy_.store_get) return deny("capability 'host_store_get' is disabled");
            if (!check_key_field(*args_obj, "key", false)) return false;
            if (!check_kind_name(*args_obj, true)) return false;
        } else if (capability == "host_store_list") {
            if (!policy_.store_get) return deny("capability 'host_store_list' is disabled");
            if (!check_key_field(*args_obj, "prefix", true)) return false;
            if (!check_kind_name(*args_obj, false)) return false;
        } else if (capability == "sync_facts") {
            if (!policy_.store_get) return deny("capability 'sync_facts' is disabled");
            auto kit = args_obj->find("kind");
            const std::string* kind = (kit != args_obj->end()) ? kit->second.as_string() : nullptr;
            if (!kind || kind->empty()) return deny("sync_facts requires non-empty string 'kind'");
            if (!check_key_field(*args_obj, "key", true)) return false;
        } else if (capability == "host_store_history") {
            if (!policy_.store_get) return deny("capability 'host_store_history' is disabled");
            auto kit = args_obj->find("kind");
            auto nit = args_obj->find("name");
            const std::string* kind = (kit != args_obj->end()) ? kit->second.as_string() : nullptr;
            const std::string* name = (nit != args_obj->end()) ? nit->second.as_string() : nullptr;
            if (kit != args_obj->end() && !kind) return deny("host_store_history 'kind' must be a string");
            if (nit != args_obj->end() && !name) return deny("host_store_history 'name' must be a string");
            if (kind && !kind->empty()) {
                if (!check_key_str(*kind, false)) return false;
                if (!check_key_str(*kind + "/", false)) return false;
            }
            if (name && !name->empty()) {
                if (!check_key_str(*name, false)) return false;
                if (kind && !kind->empty() && !check_key_str(*kind + "/" + *name, false)) return false;
            }
        } else if (capability == "store_txn") {
            if (!policy_.store_txn) return deny("capability 'store_txn' is disabled");
            if (!check_key_field(*args_obj, "key", false)) return false;
        } else if (capability == "host_store_commit") {
            if (!policy_.store_txn) return deny("capability 'host_store_commit' is disabled");
            auto oit = args_obj->find("ops");
            const detail::JsonArray* ops = (oit != args_obj->end()) ? oit->second.as_array() : nullptr;
            if (!ops) return deny("host_store_commit requires array 'ops'");
            for (const auto& item : *ops) {
                const auto* io = item.as_object();
                if (!io) return deny("host_store_commit 'ops' items must be objects");
                if (!check_kind_name(*io, true)) return false;
            }
        } else if (capability == "sprint_store_cas_tx") {
            if (!policy_.store_txn) return deny("capability 'sprint_store_cas_tx' is disabled");
            for (const char* map_name : {"expected", "writes"}) {
                auto mit = args_obj->find(map_name);
                const detail::JsonObject* mp = (mit != args_obj->end()) ? mit->second.as_object() : nullptr;
                if (mp) {
                    for (const auto& kv : *mp) {
                        if (!check_key_str(kv.first, false)) return false;
                    }
                }
            }
        } else if (capability == "vault_secret_ref") {
            if (!policy_.vault_secret_ref) return deny("capability 'vault_secret_ref' is disabled");
        } else if (capability == "job_request") {
            if (!policy_.job_request) return deny("capability 'job_request' is disabled");
            if (!policy_.allowed_job_kinds.empty()) {
                auto kit = args_obj->find("kind");
                const std::string* kind = (kit != args_obj->end()) ? kit->second.as_string() : nullptr;
                if (!kind || kind->empty()) return deny("job_request requires non-empty string 'kind'");
                if (std::find(policy_.allowed_job_kinds.begin(), policy_.allowed_job_kinds.end(), *kind) ==
                    policy_.allowed_job_kinds.end()) {
                    return deny("job kind '" + *kind + "' is not in allowed_job_kinds");
                }
            }
        } else if (capability == "jobs_reserve_claim" || capability == "jobs_reserve_release" ||
                   capability == "jobs_active_reserves" || capability == "jobs_now_ms" ||
                   capability == "host_clock_now") {
            if (!policy_.job_request) return deny("capability '" + capability + "' is disabled");
        } else if (capability == "bus_send" || capability == "bus_who") {
            if (!policy_.bus_access) return deny("capability '" + capability + "' is disabled");
        } else if (capability == "host_has_grant" || capability == "host_caller") {
            if (!policy_.host_grants) return deny("capability '" + capability + "' is disabled");
        } else if (capability == "trace_emit") {
            if (!policy_.trace_emit) return deny("capability 'trace_emit' is disabled");
        } else if (capability == "config_pin" || capability == "host_fault_mode") {
            if (!policy_.config_pin) return deny("capability '" + capability + "' is disabled");
        } else {
            return deny("capability '" + capability + "' is not permitted by host policy");
        }

        if (!dry_run_) {
            contextual_copy = contextual_dispatcher_;
            custom_copy = custom_dispatcher_;
        }
    }
    if (contextual_copy) {
        bool handled = false;
        const bool ok = contextual_copy(capability, args_json, call_ctx, out, handled);
        if (handled) {
            std::lock_guard<std::mutex> lock(mu_);
            record_audit_locked(capability, ok, ok ? "engine" : out);
            return ok;
        }
    } else if (custom_copy) {
        bool handled = false;
        const bool ok = custom_copy(capability, args_json, out, handled);
        if (handled) {
            std::lock_guard<std::mutex> lock(mu_);
            record_audit_locked(capability, ok, ok ? "engine" : out);
            return ok;
        }
    }

    {
        std::lock_guard<std::mutex> lock(mu_);
        auto fail_cap = [&](std::string msg) -> bool {
            out = std::move(msg);
            record_audit_locked(capability, false, out);
            return false;
        };

        // Nothing took the call. A host that is not in-memory has no store, no job runner and (without a
        // sink) no trace to answer from: refuse by name rather than report a commit, a job or a record
        // that exists only in this object (audit 2026-12-22, 06 H4).
        if (!memory_backed_ &&
            (capability == "store_get" || capability == "store_txn" || capability == "job_request" ||
             (capability == "trace_emit" && !trace_sink_))) {
            return fail_cap("host capability '" + capability + "' is not wired in this host");
        }

        if (capability == "store_get") {
            if (!policy_.store_get) {
                return fail_cap("capability 'store_get' is disabled");
            }
            auto it = args_obj->find("key");
            const std::string* key = (it != args_obj->end()) ? it->second.as_string() : nullptr;
            if (!key) {
                return fail_cap("store_get requires string 'key'");
            }
            std::string kerr;
            if (!validate_key_locked(*key, kerr)) {
                return fail_cap(kerr);
            }
            auto kv_it = kv_.find(*key);
            out = (kv_it == kv_.end()) ? "null" : kv_it->second;
            record_audit_locked(capability, true, "key=" + *key);
            return true;
        }

        if (capability == "store_txn") {
            if (!policy_.store_txn) {
                return fail_cap("capability 'store_txn' is disabled");
            }
            auto ops_it = args_obj->find("ops");
            const detail::JsonArray* ops =
                (ops_it != args_obj->end()) ? ops_it->second.as_array() : nullptr;
            if (!ops) {
                return fail_cap("store_txn requires array 'ops'");
            }

            // Stage writes before committing so any validation/CAS failure aborts the whole txn.
            std::map<std::string, std::optional<std::string>> staged;
            for (size_t i = 0; i < ops->size(); ++i) {
                const auto* op_obj = (*ops)[i].as_object();
                if (!op_obj) {
                    return fail_cap("store_txn op must be object");
                }
                auto key_it = op_obj->find("key");
                const std::string* key =
                    (key_it != op_obj->end()) ? key_it->second.as_string() : nullptr;
                if (!key) {
                    return fail_cap("store_txn op missing string 'key'");
                }
                std::string kerr;
                if (!validate_key_locked(*key, kerr)) {
                    return fail_cap(kerr);
                }

                std::string kind = "set";
                auto kind_it = op_obj->find("op");
                if (kind_it != op_obj->end()) {
                    const std::string* ks = kind_it->second.as_string();
                    if (!ks) {
                        return fail_cap("store_txn 'op' must be string");
                    }
                    kind = *ks;
                }

                if (kind == "del") {
                    staged[*key] = std::nullopt;
                    continue;
                }
                if (kind != "set" && kind != "cas") {
                    return fail_cap("unknown store_txn op '" + kind + "'");
                }
                auto val_it = op_obj->find("value");
                if (val_it == op_obj->end()) {
                    return fail_cap("store_txn '" + kind + "' requires 'value'");
                }
                std::string bad_handle;
                if (!contains_secret_ref_handles(val_it->second, secret_handles_, bad_handle)) {
                    return fail_cap("store_txn rejected unknown SecretRef handle '" + bad_handle + "'");
                }

                if (kind == "cas") {
                    auto exp_it = op_obj->find("expected");
                    if (exp_it == op_obj->end()) {
                        return fail_cap("store_txn 'cas' requires 'expected'");
                    }
                    detail::JsonValue current_val(nullptr);
                    auto staged_it = staged.find(*key);
                    if (staged_it != staged.end()) {
                        if (staged_it->second.has_value()) {
                            std::string perr;
                            if (!detail::parse_json(*staged_it->second, current_val, perr)) {
                                return fail_cap("store_txn corrupted staged JSON on '" + *key + "': " + perr);
                            }
                        }
                    } else {
                        auto kv_it = kv_.find(*key);
                        if (kv_it != kv_.end()) {
                            std::string perr;
                            if (!detail::parse_json(kv_it->second, current_val, perr)) {
                                return fail_cap("store_txn corrupted stored JSON on '" + *key + "': " + perr);
                            }
                        }
                    }
                    if (current_val != exp_it->second) {
                        return fail_cap("store_txn CAS mismatch on key '" + *key + "'");
                    }
                }
                staged[*key] = detail::json_dump(val_it->second);
            }

            for (const auto& entry : staged) {
                if (entry.second.has_value()) {
                    kv_[entry.first] = *entry.second;
                } else {
                    kv_.erase(entry.first);
                }
            }
            out = "{\"committed\":true,\"ops\":" + std::to_string(ops->size()) + "}";
            record_audit_locked(capability, true, "ops=" + std::to_string(ops->size()));
            return true;
        }

        if (capability == "vault_secret_ref") {
            if (!policy_.vault_secret_ref) {
                return fail_cap("capability 'vault_secret_ref' is disabled");
            }
            auto it = args_obj->find("secret_id");
            const std::string* id = (it != args_obj->end()) ? it->second.as_string() : nullptr;
            if (!id || id->empty()) {
                return fail_cap("vault_secret_ref requires non-empty string 'secret_id'");
            }
            auto sec_it = secrets_.find(*id);
            if (sec_it == secrets_.end()) {
                return fail_cap("unknown vault secret_id '" + *id + "'");
            }
            ++secret_seq_;
            std::string handle = format_handle(secret_seq_, *id);
            while (secret_handles_.size() >= kMaxSecretHandles && !secret_handle_order_.empty()) {
                secret_handles_.erase(secret_handle_order_.front());
                secret_handle_order_.pop_front();
            }
            secret_handles_[handle] = *id;
            secret_handle_order_.push_back(handle);
            // Never return sec_it->second.raw_value across the Starlark boundary.
            out = "{\"handle\":" + detail::json_escape(handle) +
                  ",\"scope\":" + detail::json_escape(sec_it->second.scope) + "}";
            record_audit_locked(capability, true, "secret_id=" + *id + " handle=" + handle);
            return true;
        }

        if (capability == "job_request") {
            if (!policy_.job_request) {
                return fail_cap("capability 'job_request' is disabled");
            }
            auto kind_it = args_obj->find("kind");
            const std::string* kind =
                (kind_it != args_obj->end()) ? kind_it->second.as_string() : nullptr;
            if (!kind || kind->empty()) {
                return fail_cap("job_request requires non-empty string 'kind'");
            }
            if (!policy_.allowed_job_kinds.empty() &&
                std::find(policy_.allowed_job_kinds.begin(), policy_.allowed_job_kinds.end(), *kind) ==
                    policy_.allowed_job_kinds.end()) {
                return fail_cap("job kind '" + *kind + "' is not in allowed_job_kinds");
            }
            auto payload_it = args_obj->find("payload");
            detail::JsonValue payload =
                (payload_it != args_obj->end()) ? payload_it->second : detail::JsonValue(nullptr);
            std::string bad_handle;
            if (!contains_secret_ref_handles(payload, secret_handles_, bad_handle)) {
                return fail_cap("job_request rejected unknown SecretRef handle '" + bad_handle + "'");
            }
            const uint64_t job_seq = ++job_seq_;
            if (jobs_.size() >= kMaxJobSubmissions) {
                jobs_.pop_front();
                ++dropped_jobs_;
                if (dropped_jobs_ == 1 || (dropped_jobs_ % kMaxJobSubmissions) == 0) {
                    std::fprintf(stderr,
                                 "nexus starlark: CapabilityHost jobs evicted oldest entries "
                                 "(dropped=%llu, cap=%zu)\n",
                                 static_cast<unsigned long long>(dropped_jobs_),
                                 kMaxJobSubmissions);
                }
            }
            jobs_.push_back(JobSubmission{job_seq, *kind, detail::json_dump(payload)});
            out = "{\"accepted\":true,\"seq\":" + std::to_string(job_seq) +
                  ",\"kind\":" + detail::json_escape(*kind) + "}";
            record_audit_locked(capability, true, "kind=" + *kind);
            return true;
        }

        if (capability == "trace_emit") {
            if (!policy_.trace_emit) {
                return fail_cap("capability 'trace_emit' is disabled");
            }
            auto act_it = args_obj->find("action");
            const std::string* action =
                (act_it != args_obj->end()) ? act_it->second.as_string() : nullptr;
            if (!action || action->empty()) {
                return fail_cap("trace_emit requires non-empty string 'action'");
            }
            auto fields_it = args_obj->find("fields");
            detail::JsonValue fields = (fields_it != args_obj->end())
                                           ? fields_it->second
                                           : detail::JsonValue(detail::JsonObject{});
            if (!fields.is_object()) {
                return fail_cap("trace_emit 'fields' must be a dict/object");
            }
            const uint64_t tseq = ++trace_seq_;
            const std::string clean_act = scrubber_ ? scrubber_(*action) : *action;
            const std::string raw_fields = detail::json_dump(fields);
            const std::string clean_fields = scrubber_ ? scrubber_(raw_fields) : raw_fields;
            emitted = TraceRecord{tseq, clean_act, clean_fields};
            if (traces_.size() >= kMaxTraceRecords) {
                traces_.pop_front();
                ++dropped_traces_;
                if (dropped_traces_ == 1 || (dropped_traces_ % kMaxTraceRecords) == 0) {
                    std::fprintf(stderr,
                                 "nexus starlark: CapabilityHost traces evicted oldest entries "
                                 "(dropped=%llu, cap=%zu)\n",
                                 static_cast<unsigned long long>(dropped_traces_),
                                 kMaxTraceRecords);
                }
            }
            traces_.push_back(emitted);
            sink_copy = trace_sink_;
            emit_sink = static_cast<bool>(sink_copy);
            out = "true";
            record_audit_locked(capability, true, "action=" + *action);
        } else if (capability == "config_pin") {
            if (!policy_.config_pin) {
                return fail_cap("capability 'config_pin' is disabled");
            }
            auto it = args_obj->find("name");
            const std::string* name = (it != args_obj->end()) ? it->second.as_string() : nullptr;
            if (!name || name->empty()) {
                return fail_cap("config_pin requires non-empty string 'name'");
            }
            auto pin_it = pins_.find(*name);
            if (pin_it == pins_.end()) {
                return fail_cap("unknown config pin '" + *name + "'");
            }
            out = pin_it->second;
            record_audit_locked(capability, true, "pin=" + *name);
            return true;
        } else {
            return fail_cap("unknown host capability '" + capability + "'");
        }
    }

    if (emit_sink && sink_copy) {
        sink_copy(emitted);
    }
    return true;
}

void CapabilityHost::reset_dry_run_state() {
    std::lock_guard<std::mutex> lock(mu_);
    if (!dry_run_) {
        return;
    }
    seq_ = 0;
    secret_seq_ = 0;
    job_seq_ = 0;
    trace_seq_ = 0;
    dropped_audits_ = 0;
    dropped_traces_ = 0;
    dropped_jobs_ = 0;
    kv_.clear();
    secret_handles_.clear();
    secret_handle_order_.clear();
    jobs_.clear();
    traces_.clear();
    audits_.clear();
}

std::unique_ptr<CapabilityHost> CapabilityHost::make_dry_run_sandbox() const {
    std::lock_guard<std::mutex> lock(mu_);
    auto sandbox = std::make_unique<CapabilityHost>(policy_, true);
    sandbox->pins_ = pins_;
    // Copy only secret IDs & scopes with a masked dry-run placeholder; real secret bytes never enter sandbox.
    for (const auto& kv : secrets_) {
        sandbox->secrets_[kv.first] = SecretSlot{kv.second.scope, "[DRY_RUN_MASKED]"};
    }
    return sandbox;
}

std::vector<AuditEntry> CapabilityHost::audit_log(
    uint64_t* out_dropped, uint64_t* out_first_retained_seq) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (out_dropped) *out_dropped = dropped_audits_;
    if (out_first_retained_seq) {
        *out_first_retained_seq = audits_.empty() ? 0u : audits_.front().seq;
    }
    return std::vector<AuditEntry>(audits_.begin(), audits_.end());
}

std::vector<TraceRecord> CapabilityHost::trace_records() const {
    std::lock_guard<std::mutex> lock(mu_);
    return std::vector<TraceRecord>(traces_.begin(), traces_.end());
}

std::string CapabilityHost::trace_ndjson() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::string out;
    for (const auto& r : traces_) {
        out += r.to_ndjson();
        out.push_back('\n');
    }
    return out;
}

std::vector<JobSubmission> CapabilityHost::jobs() const {
    std::lock_guard<std::mutex> lock(mu_);
    return std::vector<JobSubmission>(jobs_.begin(), jobs_.end());
}

size_t CapabilityHost::audit_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    return audits_.size();
}

RetentionStats CapabilityHost::retention_stats() const {
    std::lock_guard<std::mutex> lock(mu_);
    RetentionStats st{};
    st.dropped_audits = dropped_audits_;
    st.dropped_traces = dropped_traces_;
    st.dropped_jobs = dropped_jobs_;
    st.audit_first_retained_seq = audits_.empty() ? 0u : audits_.front().seq;
    return st;
}

uint64_t CapabilityHost::dropped_audits() const {
    std::lock_guard<std::mutex> lock(mu_);
    return dropped_audits_;
}

uint64_t CapabilityHost::dropped_traces() const {
    std::lock_guard<std::mutex> lock(mu_);
    return dropped_traces_;
}

uint64_t CapabilityHost::dropped_jobs() const {
    std::lock_guard<std::mutex> lock(mu_);
    return dropped_jobs_;
}

// ---------------------------------------------------------------------------
// CompiledBundle
// ---------------------------------------------------------------------------

CompiledBundle::CompiledBundle(
    NexusA13Bundle* raw,
    uint64_t generation,
    size_t module_count,
    size_t test_count,
    std::string schemas_json,
    std::string pins_json)
    : raw_(raw),
      generation_(generation),
      module_count_(module_count),
      test_count_(test_count),
      schemas_json_(std::move(schemas_json)),
      pins_json_(std::move(pins_json)) {}

CompiledBundle::~CompiledBundle() {
    if (raw_) {
        nexus_a13_bundle_free(raw_);
        raw_ = nullptr;
    }
}

size_t CompiledBundle::frozen_heap_bytes() const {
    return raw_ ? nexus_a13_bundle_frozen_heap_bytes(raw_) : 0u;
}

// ---------------------------------------------------------------------------
// StarlarkHost
// ---------------------------------------------------------------------------

StarlarkHost::StarlarkHost(CapabilityHost& host, EvalLimits default_limits)
    : host_(host), default_limits_(default_limits) {}

ReloadResult StarlarkHost::load_modules(
    const std::vector<ModuleSource>& modules, std::optional<EvalLimits> compile_limits) {
    std::lock_guard<std::mutex> lock(reload_mu_);
    ++reload_seq_;
    return load_modules_locked(modules, compile_limits);
}

ReloadResult StarlarkHost::load_modules_locked(
    const std::vector<ModuleSource>& modules, std::optional<EvalLimits> compile_limits) {
    return install_candidate_locked(compile_candidate_locked(modules, compile_limits));
}

PreparedReload::PreparedReload() = default;
PreparedReload::PreparedReload(PreparedReload&&) noexcept = default;
PreparedReload& PreparedReload::operator=(PreparedReload&&) noexcept = default;
PreparedReload::~PreparedReload() = default;

void PreparedReload::BundleFree::operator()(NexusA13Bundle* raw) const {
    if (raw) nexus_a13_bundle_free(raw);
}

PreparedReload StarlarkHost::compile_candidate_locked(
    const std::vector<ModuleSource>& modules, std::optional<EvalLimits> compile_limits) const {
    auto start = std::chrono::steady_clock::now();

    // A provisional live bundle (the packaged floor) is no base for schema and pin evolution: the next bundle is judged
    // as a first load.
    const std::shared_ptr<const CompiledBundle> live = live_bundle();
    const std::shared_ptr<const CompiledBundle> prev = live_is_provisional_ ? nullptr : live;
    const char* prev_schemas =
        (prev && !prev->schemas_json().empty()) ? prev->schemas_json().c_str() : nullptr;
    const char* prev_pins =
        (prev && !prev->pins_json().empty()) ? prev->pins_json().c_str() : nullptr;

    if (compile_fault_for_test_.load(std::memory_order_relaxed)) {
        throw std::runtime_error("compile fault for test");
    }
    PreparedReload out;
    out.outcome_ = PreparedReload::Outcome::failed;
    out.base_generation_ = live ? live->generation() : 0;
    out.base_seq_ = reload_seq_;

    // The compile runs its module bodies and test_* against a dry-run copy: nothing it does reaches the
    // real host, so it may run on any thread.
    std::unique_ptr<CapabilityHost> sandbox = host_.make_dry_run_sandbox();
    HostCallScope compile_scope{sandbox.get(), {}};
    NexusA13HostCallbacks callbacks{};
    callbacks.host_ctx = &compile_scope;
    callbacks.host_invoke = host_invoke_trampoline;
    callbacks.test_reset = host_test_reset_trampoline;

    std::vector<NexusA13ModuleInput> inputs;
    inputs.reserve(modules.size());
    for (const auto& m : modules) {
        if (m.name.empty() || m.name.find('\0') != std::string::npos) {
            out.error_ = "invalid module name (empty or embedded NUL)";
            return out;
        }
        NexusA13ModuleInput item{};
        item.name = m.name.c_str();
        item.source = m.source.data();
        item.source_len = m.source.size();
        inputs.push_back(item);
    }

    EvalLimits limits = compile_limits.value_or(default_limits_);
    NexusA13CompileResult res = nexus_a13_compile_bundle(
        inputs.empty() ? nullptr : inputs.data(),
        inputs.size(),
        to_ffi_limits(limits),
        callbacks,
        prev_schemas,
        prev_pins);
    out.raw_.reset(res.bundle);

    out.compile_duration_us_ = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start)
            .count());

    out.schemas_json_ = take_owned_str(res.schemas_json);
    out.pins_json_ = take_owned_str(res.pins_json);
    out.error_ = take_owned_str(res.error);

    if (!out.raw_) {
        return out;
    }
    out.outcome_ = PreparedReload::Outcome::compiled;
    out.module_count_ = nexus_a13_bundle_module_count(out.raw_.get());
    out.test_count_ = res.test_count;
    return out;
}

ReloadResult StarlarkHost::install_candidate_locked(PreparedReload&& candidate) {
    const uint64_t prev_gen = live_generation();
    if (candidate.outcome_ != PreparedReload::Outcome::compiled || !candidate.raw_) {
        {
            std::lock_guard<std::mutex> live_lock(live_mu_);
            last_error_ = candidate.error_;
        }
        ReloadResult out{};
        out.ok = false;
        out.generation = prev_gen;
        out.compile_duration_us = candidate.compile_duration_us_;
        out.error = candidate.error_;
        return out;
    }

    const size_t mod_count = candidate.module_count_;
    const size_t test_count = candidate.test_count_;
    uint64_t new_gen = next_generation_++;
    auto next_bundle = std::make_shared<const CompiledBundle>(
        candidate.raw_.release(), new_gen, mod_count, test_count,
        std::move(candidate.schemas_json_), std::move(candidate.pins_json_));

    {
        std::lock_guard<std::mutex> live_lock(live_mu_);
        live_ = next_bundle;
        last_error_.clear();
    }
    live_is_provisional_ = false;

    ReloadResult out{};
    out.ok = true;
    out.generation = new_gen;
    out.module_count = mod_count;
    out.test_count = test_count;
    out.compile_duration_us = candidate.compile_duration_us_;
    // The previous filesystem fingerprints described the bundle just replaced.
    last_loaded_stat_stamp_.reset();
    last_loaded_digest_.reset();
    rejected_game_tree_.reset();
    return out;
}

namespace {

bool stat_file_meta(const std::filesystem::path& p, std::string& out_stamp) {
#if defined(_WIN32)
    struct _stat64 st {};
    if (_wstat64(p.c_str(), &st) != 0) return false;
    out_stamp += std::to_string(static_cast<long long>(st.st_dev));
    out_stamp.push_back(':');
    out_stamp += std::to_string(static_cast<long long>(st.st_ino));
    out_stamp.push_back(':');
    out_stamp += std::to_string(static_cast<long long>(st.st_size));
    out_stamp.push_back(':');
    out_stamp += std::to_string(static_cast<long long>(st.st_mtime));
    out_stamp.push_back(':');
    out_stamp += std::to_string(static_cast<long long>(st.st_ctime));
    return true;
#else
    struct stat st {};
    if (::stat(p.c_str(), &st) != 0) return false;
    out_stamp += std::to_string(static_cast<long long>(st.st_dev));
    out_stamp.push_back(':');
    out_stamp += std::to_string(static_cast<unsigned long long>(st.st_ino));
    out_stamp.push_back(':');
    out_stamp += std::to_string(static_cast<long long>(st.st_size));
    out_stamp.push_back(':');
#if defined(__APPLE__)
    out_stamp += std::to_string(static_cast<long long>(st.st_mtimespec.tv_sec));
    out_stamp.push_back('.');
    out_stamp += std::to_string(static_cast<long long>(st.st_mtimespec.tv_nsec));
    out_stamp.push_back(':');
    out_stamp += std::to_string(static_cast<long long>(st.st_ctimespec.tv_sec));
    out_stamp.push_back('.');
    out_stamp += std::to_string(static_cast<long long>(st.st_ctimespec.tv_nsec));
#else
    out_stamp += std::to_string(static_cast<long long>(st.st_mtim.tv_sec));
    out_stamp.push_back('.');
    out_stamp += std::to_string(static_cast<long long>(st.st_mtim.tv_nsec));
    out_stamp.push_back(':');
    out_stamp += std::to_string(static_cast<long long>(st.st_ctim.tv_sec));
    out_stamp.push_back('.');
    out_stamp += std::to_string(static_cast<long long>(st.st_ctim.tv_nsec));
#endif
    return true;
#endif
}

bool collect_game_tree_stat_stamp(
    const std::string& repo_root,
    std::vector<std::filesystem::path>& out_files,
    std::string& out_stamp,
    std::string& out_error) {
    namespace fs = std::filesystem;
    const fs::path game_dir = fs::path(repo_root) / "scripts";
    bool exists = false;
    if (!inspect_script_directory(game_dir, false, exists, out_error)) {
        return false;
    }

    static const char* kSubdirs[] = {"prelude", "policy", "tools", "fleet", "sprint", "views"};
    out_files.clear();
    for (const char* sub : kSubdirs) {
        const fs::path d = game_dir / sub;
        if (!inspect_script_directory(d, true, exists, out_error) ||
            (exists && !collect_star_files(d, out_files, out_error))) {
            return false;
        }
    }
    std::sort(out_files.begin(), out_files.end());

    // Prefix with a non-empty version tag so even an empty directory has a distinct sentinel stamp.
    out_stamp = "v1:";
    out_stamp.reserve(3 + out_files.size() * 64);
    for (const auto& p : out_files) {
        out_stamp += p.generic_string();
        out_stamp.push_back('=');
        if (!stat_file_meta(p, out_stamp)) {
            out_error = "failed to stat Starlark file: " + p.string();
            return false;
        }
        out_stamp.push_back('\n');
    }
    return true;
}

bool read_game_tree_modules(
    const std::string& repo_root,
    const std::vector<std::filesystem::path>& star_files,
    std::vector<ModuleSource>& out_modules,
    std::string& out_digest,
    std::string& out_error) {
    namespace fs = std::filesystem;
    out_modules.clear();
    out_modules.reserve(star_files.size());
    std::string digest_acc = "v1:";
    for (const auto& p : star_files) {
        std::string content;
        if (!read_file_exact(p, content, out_error)) {
            return false;
        }
        const std::string rel_s = p.lexically_relative(fs::path(repo_root)).generic_string();
        digest_acc += rel_s;
        digest_acc.push_back('\0');
        digest_acc += content;
        digest_acc.push_back('\0');
        out_modules.push_back(ModuleSource{rel_s, std::move(content)});
    }
    out_digest = std::move(digest_acc);
    return true;
}

} // namespace

ReloadResult StarlarkHost::load_game_tree(
    const std::string& repo_root,
    std::optional<EvalLimits> compile_limits,
    std::vector<ModuleSource>* out_sources) {
    std::lock_guard<std::mutex> lock(reload_mu_);
    ++reload_seq_;
    std::vector<std::filesystem::path> star_files;
    std::string stamp;
    std::string err;
    if (!collect_game_tree_stat_stamp(repo_root, star_files, stamp, err)) {
        {
            std::lock_guard<std::mutex> live_lock(live_mu_);
            last_error_ = err;
        }
        ReloadResult rep{};
        rep.ok = false;
        rep.generation = live_generation();
        rep.error = err;
        return rep;
    }
    std::vector<ModuleSource> modules;
    std::string digest;
    if (!read_game_tree_modules(repo_root, star_files, modules, digest, err)) {
        {
            std::lock_guard<std::mutex> live_lock(live_mu_);
            last_error_ = err;
        }
        ReloadResult rep{};
        rep.ok = false;
        rep.generation = live_generation();
        rep.error = err;
        return rep;
    }
    EvalLimits eff = compile_limits.value_or(game_tree_compile_limits());
    ReloadResult res = load_modules_locked(modules, eff);
    if (res.ok) {
        last_loaded_stat_stamp_ = std::move(stamp);
        last_loaded_digest_ = std::move(digest);
        if (out_sources) *out_sources = std::move(modules);
    } else {
        rejected_game_tree_ = RejectedGameTree{std::move(stamp), std::move(digest), eff, res.error};
    }
    return res;
}

ReloadResult StarlarkHost::load_kept_game_tree(
    const std::vector<ModuleSource>& modules,
    std::optional<EvalLimits> compile_limits,
    bool provisional) {
    std::lock_guard<std::mutex> lock(reload_mu_);
    ++reload_seq_;
    // load_modules_locked forgets the refused tree when a bundle goes live. Here the bundle going live is not the
    // tree on disk, so the refusal of that tree is carried over it.
    std::optional<RejectedGameTree> rejected = std::move(rejected_game_tree_);
    ReloadResult res = load_modules_locked(modules, compile_limits.value_or(game_tree_compile_limits()));
    rejected_game_tree_ = std::move(rejected);
    if (res.ok) live_is_provisional_ = provisional;
    // Whether the kept bundle went live or was refused too, the error said is the refusal of the tree on disk.
    if (rejected_game_tree_) {
        std::lock_guard<std::mutex> live_lock(live_mu_);
        last_error_ = rejected_game_tree_->error;
    }
    return res;
}

ReloadResult StarlarkHost::unchanged_reload(bool* out_changed) {
    // Restoring the exact last-good source resolves the prior error without compiling.
    if (out_changed) *out_changed = false;
    std::lock_guard<std::mutex> live_lock(live_mu_);
    last_error_.clear();
    ReloadResult out{};
    out.ok = true;
    out.generation = live_->generation();
    out.module_count = live_->module_count();
    out.test_count = live_->test_count();
    return out;
}

ReloadResult StarlarkHost::reload_game_tree_if_changed(
    const std::string& repo_root,
    bool* out_changed,
    std::optional<EvalLimits> compile_limits,
    std::vector<ModuleSource>* out_sources) {
    // Both halves under one lock: what was prepared is always against the bundle in force.
    std::lock_guard<std::mutex> lock(reload_mu_);
    return publish_prepared_locked(prepare_game_tree_locked(repo_root, compile_limits), out_changed, nullptr,
                                   out_sources);
}

PreparedReload StarlarkHost::prepare_game_tree_reload(
    const std::string& repo_root,
    std::optional<EvalLimits> compile_limits) {
    std::lock_guard<std::mutex> lock(reload_mu_);
    return prepare_game_tree_locked(repo_root, compile_limits);
}

ReloadResult StarlarkHost::publish_prepared(
    PreparedReload&& prepared,
    bool* out_changed,
    bool* out_stale,
    std::vector<ModuleSource>* out_sources) {
    std::lock_guard<std::mutex> lock(reload_mu_);
    return publish_prepared_locked(std::move(prepared), out_changed, out_stale, out_sources);
}

namespace {
// The digest a tree that threw is remembered by: never a real one (a real digest is empty, for no files, or holds
// a NUL after each file's name), so only the stamp can match it.
const char* const kThrewDigest = "(the compile threw)";
} // namespace

PreparedReload StarlarkHost::prepare_game_tree_locked(
    const std::string& repo_root,
    std::optional<EvalLimits> compile_limits) const {
    auto cur = live_bundle();
    PreparedReload out;
    out.outcome_ = PreparedReload::Outcome::failed;
    out.base_generation_ = cur ? cur->generation() : 0;
    out.base_seq_ = reload_seq_;

    std::vector<std::filesystem::path> star_files;
    std::string stamp;
    if (!collect_game_tree_stat_stamp(repo_root, star_files, stamp, out.error_)) {
        return out;
    }

    if (cur && last_loaded_stat_stamp_.has_value() && stamp == *last_loaded_stat_stamp_) {
        out.outcome_ = PreparedReload::Outcome::unchanged;
        return out;
    }
    const EvalLimits eff = compile_limits.value_or(game_tree_compile_limits());
    const bool same_limits = rejected_game_tree_ && same_compile_limits(rejected_game_tree_->limits, eff);
    if (same_limits && stamp == rejected_game_tree_->stat_stamp) {
        out.outcome_ = PreparedReload::Outcome::rejected;
        out.error_ = rejected_game_tree_->error;
        return out;
    }

    // Metadata changed (or first load): read file contents and check content digest before compiling. Reading and
    // compiling may throw (out of memory, say): that refuses this tree as a failed compile does (the bundle in
    // force stays, the error is recorded), and its stamp is kept so the same tree is not tried again until it
    // changes.
    try {
        std::vector<ModuleSource> modules;
        std::string digest;
        if (!read_game_tree_modules(repo_root, star_files, modules, digest, out.error_)) {
            return out;
        }

        if (cur && last_loaded_digest_.has_value() && digest == *last_loaded_digest_) {
            out.outcome_ = PreparedReload::Outcome::unchanged;
            out.has_stat_stamp_ = true;
            out.stat_stamp_ = std::move(stamp);
            return out;
        }
        if (same_limits && digest == rejected_game_tree_->digest) {
            out.outcome_ = PreparedReload::Outcome::rejected;
            out.error_ = rejected_game_tree_->error;
            out.has_stat_stamp_ = true;
            out.stat_stamp_ = std::move(stamp);
            return out;
        }

        out = compile_candidate_locked(modules, eff);
        out.has_digest_ = true;
        out.digest_ = std::move(digest);
        out.sources_ = std::move(modules);
    } catch (const std::exception& e) {
        out.outcome_ = PreparedReload::Outcome::failed;
        out.raw_.reset();
        out.error_ = std::string("the compile failed to run: ") + e.what();
        out.has_digest_ = true;
        out.digest_ = kThrewDigest;
    } catch (...) {
        out.outcome_ = PreparedReload::Outcome::failed;
        out.raw_.reset();
        out.error_ = "the compile failed to run";
        out.has_digest_ = true;
        out.digest_ = kThrewDigest;
    }
    out.has_stat_stamp_ = true;
    out.stat_stamp_ = std::move(stamp);
    out.limits_ = eff;
    return out;
}

ReloadResult StarlarkHost::publish_prepared_locked(
    PreparedReload&& prepared,
    bool* out_changed,
    bool* out_stale,
    std::vector<ModuleSource>* out_sources) {
    if (out_changed) *out_changed = false;
    if (out_stale) *out_stale = false;
    const uint64_t live_gen = live_generation();
    if (prepared.outcome_ == PreparedReload::Outcome::none) {
        ReloadResult out{};
        out.generation = live_gen;
        out.error = "no reload was prepared";
        return out;
    }
    if (prepared.base_seq_ != reload_seq_ || prepared.base_generation_ != live_gen) {
        // Another load or reload ran while this one was prepared: the bundle in force, or what the host
        // remembers of the tree, may not be what it was checked against (schemas and pins included).
        // Nothing changes, the recorded error included; the caller looks again.
        if (out_stale) *out_stale = true;
        ReloadResult out{};
        out.generation = live_gen;
        out.error = "the bundle in force changed while this reload was prepared";
        return out;
    }
    ++reload_seq_;

    switch (prepared.outcome_) {
    case PreparedReload::Outcome::unchanged:
        if (prepared.has_stat_stamp_) last_loaded_stat_stamp_ = std::move(prepared.stat_stamp_);
        return unchanged_reload(out_changed);
    case PreparedReload::Outcome::rejected: {
        if (prepared.has_stat_stamp_ && rejected_game_tree_) {
            rejected_game_tree_->stat_stamp = std::move(prepared.stat_stamp_);
        }
        std::lock_guard<std::mutex> live_lock(live_mu_);
        last_error_ = prepared.error_;
        ReloadResult out{};
        out.generation = live_gen;
        out.error = last_error_;
        return out;
    }
    case PreparedReload::Outcome::compiled:
    case PreparedReload::Outcome::failed:
    case PreparedReload::Outcome::none:
        break;
    }

    const bool tree_read = prepared.has_digest_;
    std::string stamp = std::move(prepared.stat_stamp_);
    std::string digest = std::move(prepared.digest_);
    const EvalLimits limits = prepared.limits_;
    std::vector<ModuleSource> sources = std::move(prepared.sources_);
    ReloadResult res = install_candidate_locked(std::move(prepared));
    if (tree_read) {
        if (res.ok) {
            last_loaded_stat_stamp_ = std::move(stamp);
            last_loaded_digest_ = std::move(digest);
            if (out_sources) *out_sources = std::move(sources);
        } else {
            rejected_game_tree_ = RejectedGameTree{std::move(stamp), std::move(digest), limits, res.error};
        }
    }
    if (out_changed) *out_changed = res.ok;
    return res;
}

bool StarlarkHost::game_tree_needs_reload(
    const std::string& repo_root,
    std::optional<EvalLimits> compile_limits) const {
    std::unique_lock<std::mutex> lock(reload_mu_, std::try_to_lock);
    if (!lock.owns_lock()) return false;

    std::vector<std::filesystem::path> star_files;
    std::string stamp;
    std::string err;
    if (!collect_game_tree_stat_stamp(repo_root, star_files, stamp, err)) {
        return err != last_error();
    }
    if (live_bundle() && last_loaded_stat_stamp_.has_value() && stamp == *last_loaded_stat_stamp_) {
        // A reload would only clear an error left by a tree that could not be read.
        return !last_error().empty();
    }
    const EvalLimits eff =
        compile_limits.value_or(game_tree_compile_limits());
    if (rejected_game_tree_ && same_compile_limits(rejected_game_tree_->limits, eff) &&
        stamp == rejected_game_tree_->stat_stamp) {
        return last_error() != rejected_game_tree_->error;
    }
    return true;
}

ReloadResult StarlarkHost::load_from_directory(
    const std::string& dir_path,
    const std::vector<std::string>& prelude_dirs,
    std::optional<EvalLimits> compile_limits) {
    std::lock_guard<std::mutex> lock(reload_mu_);
    ++reload_seq_;
    std::vector<ModuleSource> modules;
    std::string digest;
    std::string err;
    if (!collect_modules_from_dirs(dir_path, prelude_dirs, modules, digest, err)) {
        {
            std::lock_guard<std::mutex> live_lock(live_mu_);
            last_error_ = err;
        }
        ReloadResult out{};
        out.ok = false;
        out.generation = live_generation();
        out.error = err;
        return out;
    }
    ReloadResult res = load_modules_locked(modules, compile_limits);
    if (res.ok) {
        last_loaded_digest_ = std::move(digest);
    }
    return res;
}

ReloadResult StarlarkHost::reload_if_changed(
    const std::string& dir_path,
    const std::vector<std::string>& prelude_dirs,
    bool* out_changed,
    std::optional<EvalLimits> compile_limits) {
    std::lock_guard<std::mutex> lock(reload_mu_);
    ++reload_seq_;
    std::vector<ModuleSource> modules;
    std::string digest;
    std::string err;
    if (!collect_modules_from_dirs(dir_path, prelude_dirs, modules, digest, err)) {
        if (out_changed) *out_changed = false;
        {
            std::lock_guard<std::mutex> live_lock(live_mu_);
            last_error_ = err;
        }
        ReloadResult out{};
        out.ok = false;
        out.generation = live_generation();
        out.error = err;
        return out;
    }

    auto cur = live_bundle();
    if (cur && last_loaded_digest_.has_value() && digest == *last_loaded_digest_) {
        return unchanged_reload(out_changed);
    }

    if (out_changed) *out_changed = true;
    ReloadResult res = load_modules_locked(modules, compile_limits);
    if (res.ok) {
        last_loaded_digest_ = std::move(digest);
    }
    return res;
}

namespace {

struct SliceSinkCtx {
    std::string* result_json = nullptr;
    std::string* error = nullptr;
    EvalStats* stats = nullptr;
    bool ok = false;
};

extern "C" void slice_result_trampoline(
    void* out_ctx,
    int32_t ok,
    const char* ptr,
    size_t len,
    NexusA13EvalStats stats) {
    auto* sink = static_cast<SliceSinkCtx*>(out_ctx);
    if (!sink) {
        return;
    }
    sink->ok = (ok != 0);
    if (sink->stats) {
        sink->stats->steps = stats.steps;
        sink->stats->duration_us = stats.duration_us;
    }
    if (ok != 0) {
        if (sink->result_json) {
            if (ptr && len > 0u) {
                sink->result_json->assign(ptr, len);
            } else {
                sink->result_json->clear();
            }
        }
        if (sink->error) {
            sink->error->clear();
        }
    } else {
        if (sink->result_json) {
            sink->result_json->clear();
        }
        if (sink->error) {
            if (ptr && len > 0u) {
                sink->error->assign(ptr, len);
            } else {
                sink->error->assign("Starlark call failed");
            }
        }
    }
}

} // namespace

bool StarlarkHost::call_into(
    std::string_view module_name,
    std::string_view fn_name,
    std::string_view args_json,
    std::string& out_result_json,
    std::string& out_error,
    EvalStats* out_stats,
    std::optional<EvalLimits> limits,
    const CapabilityHost::CallContext& call_ctx) const {
    const CompiledBundle* bundle_ptr = nullptr;
    std::shared_ptr<const CompiledBundle> snap_keepalive;
    {
        std::lock_guard<std::mutex> lock(live_mu_);
        snap_keepalive = live_;
        bundle_ptr = snap_keepalive.get();
    }
    if (!bundle_ptr) {
        out_result_json.clear();
        out_error.assign("no active Starlark bundle loaded");
        if (out_stats) {
            *out_stats = EvalStats{};
        }
        return false;
    }

    HostCallScope call_scope{&host_, call_ctx};
    NexusA13HostCallbacks callbacks{};
    callbacks.host_ctx = &call_scope;
    callbacks.host_invoke = host_invoke_trampoline;
    callbacks.test_reset = nullptr;

    const EvalLimits eff = limits.value_or(default_limits_);
    SliceSinkCtx sink{&out_result_json, &out_error, out_stats, false};
    nexus_a13_bundle_call_slice(
        bundle_ptr->raw(),
        module_name.data(),
        module_name.size(),
        fn_name.data(),
        fn_name.size(),
        args_json.data(),
        args_json.size(),
        to_ffi_limits(eff),
        callbacks,
        &sink,
        slice_result_trampoline);
    return sink.ok;
}

CallResult StarlarkHost::call(
    const std::string& module_name,
    const std::string& fn_name,
    const std::string& args_json,
    std::optional<EvalLimits> limits,
    const CapabilityHost::CallContext& call_ctx) const {
    CallResult out{};
    out.ok = call_into(
        module_name, fn_name, args_json, out.result_json, out.error, &out.stats, limits, call_ctx);
    return out;
}

bool StarlarkHost::call_exported_into(
    std::string_view module_name,
    std::string_view fn_name,
    std::string_view args_json,
    std::string& out_result_json,
    std::string& out_error,
    EvalStats* out_stats,
    std::optional<EvalLimits> limits,
    const CapabilityHost::CallContext& call_ctx) const {
    const CompiledBundle* bundle_ptr = nullptr;
    std::shared_ptr<const CompiledBundle> snap_keepalive;
    {
        std::lock_guard<std::mutex> lock(live_mu_);
        snap_keepalive = live_;
        bundle_ptr = snap_keepalive.get();
    }
    if (!bundle_ptr) {
        out_result_json.clear();
        out_error.assign("no active Starlark bundle loaded");
        if (out_stats) {
            *out_stats = EvalStats{};
        }
        return false;
    }

    HostCallScope call_scope{&host_, call_ctx};
    NexusA13HostCallbacks callbacks{};
    callbacks.host_ctx = &call_scope;
    callbacks.host_invoke = host_invoke_trampoline;
    callbacks.test_reset = nullptr;

    const EvalLimits eff = limits.value_or(default_limits_);
    SliceSinkCtx sink{&out_result_json, &out_error, out_stats, false};
    nexus_a13_bundle_call_exported_slice(
        bundle_ptr->raw(),
        module_name.data(),
        module_name.size(),
        fn_name.data(),
        fn_name.size(),
        args_json.data(),
        args_json.size(),
        to_ffi_limits(eff),
        callbacks,
        &sink,
        slice_result_trampoline);
    return sink.ok;
}

CallResult StarlarkHost::call_exported(
    const std::string& module_name,
    const std::string& fn_name,
    const std::string& args_json,
    std::optional<EvalLimits> limits,
    const CapabilityHost::CallContext& call_ctx) const {
    CallResult out{};
    out.ok = call_exported_into(
        module_name, fn_name, args_json, out.result_json, out.error, &out.stats, limits, call_ctx);
    return out;
}

namespace {

void ui_bytes_sink_trampoline(void* sink_ctx, const uint8_t* ptr, size_t len) {
    auto* dest = static_cast<std::vector<uint8_t>*>(sink_ctx);
    if (ptr != nullptr && len > 0) {
        dest->assign(ptr, ptr + len);
    } else {
        dest->clear();
    }
}

} // namespace

UiEvalResult StarlarkHost::eval_ui(
    const std::string& module_name,
    const std::string& fn_name,
    const std::string& ctx_json,
    std::vector<uint8_t>& out_arena_bytes,
    std::optional<EvalLimits> limits) const {
    std::shared_ptr<const CompiledBundle> snap = live_bundle();
    if (!snap) {
        UiEvalResult out{};
        out.ok = false;
        out.error = "no active Starlark bundle loaded";
        out.err_module = module_name;
        out.err_line = 1;
        out.err_col = 1;
        return out;
    }

    HostCallScope ui_scope{&host_, {}};
    NexusA13HostCallbacks callbacks{};
    callbacks.host_ctx = &ui_scope;
    callbacks.host_invoke = host_invoke_trampoline;
    callbacks.test_reset = nullptr;

    EvalLimits eff = limits.value_or(default_limits_);
    NexusA13UiEvalResult res = nexus_a13_bundle_eval_ui(
        snap->raw(),
        module_name.c_str(),
        fn_name.c_str(),
        ctx_json.c_str(),
        to_ffi_limits(eff),
        callbacks,
        &ui_bytes_sink_trampoline,
        &out_arena_bytes);

    UiEvalResult out{};
    out.ok = (res.ok != 0);
    out.error = take_owned_str(res.error);
    out.err_module = take_owned_str(res.err_module);
    out.err_line = res.err_line;
    out.err_col = res.err_col;
    out.stats.steps = res.stats.steps;
    out.stats.duration_us = res.stats.duration_us;
    return out;
}

std::shared_ptr<const CompiledBundle> StarlarkHost::live_bundle() const {
    std::lock_guard<std::mutex> lock(live_mu_);
    return live_;
}

bool StarlarkHost::has_live() const {
    return live_bundle() != nullptr;
}

uint64_t StarlarkHost::live_generation() const {
    auto b = live_bundle();
    return b ? b->generation() : 0;
}

std::string StarlarkHost::last_error() const {
    std::lock_guard<std::mutex> lock(live_mu_);
    return last_error_;
}

} // namespace nexus::starlark
