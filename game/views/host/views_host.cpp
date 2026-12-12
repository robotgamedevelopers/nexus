#include "views_host.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

namespace nexus::views {

namespace {

std::string take_owned_str(NexusViewsOwnedStr& s) {
    if (!s.ptr) {
        return {};
    }
    std::string out(s.ptr, s.len);
    nexus_views_string_free(s.ptr);
    s.ptr = nullptr;
    s.len = 0;
    return out;
}

NexusViewsEvalLimits to_ffi_limits(const EvalLimits& limits) {
    NexusViewsEvalLimits out{};
    out.max_steps = limits.max_steps;
    out.max_ticks = limits.max_ticks;
    out.max_duration_ms = limits.max_duration_ms;
    out.max_heap_bytes = limits.max_heap_bytes;
    out.max_callstack_depth = limits.max_callstack_depth;
    return out;
}

void host_invoke_trampoline(
    void* host_ctx,
    const char* cap_ptr,
    size_t cap_len,
    const char* args_json_ptr,
    size_t args_json_len,
    NexusViewsRespBuf* resp) noexcept {
    try {
        if (!host_ctx) {
            const char msg[] = "null CapabilityHost context";
            nexus_views_resp_set(resp, msg, sizeof(msg) - 1, 0);
            return;
        }
        auto* host = static_cast<CapabilityHost*>(host_ctx);
        std::string cap = (cap_ptr && cap_len > 0) ? std::string(cap_ptr, cap_len) : std::string();
        std::string args =
            (args_json_ptr && args_json_len > 0) ? std::string(args_json_ptr, args_json_len) : std::string();
        std::string out;
        bool ok = host->dispatch(cap, args, out);
        nexus_views_resp_set(resp, out.data(), out.size(), ok ? 1 : 0);
    } catch (...) {
        const char msg[] = "CapabilityHost::dispatch threw an exception";
        nexus_views_resp_set(resp, msg, sizeof(msg) - 1, 0);
    }
}

void test_reset_trampoline(void* host_ctx) noexcept {
    try {
        if (host_ctx) {
            static_cast<CapabilityHost*>(host_ctx)->reset_dry_run_state();
        }
    } catch (...) {
        // Never allow C++ exceptions to unwind across extern "C" into Rust.
    }
}

NexusViewsHostCallbacks make_callbacks(CapabilityHost* host) {
    NexusViewsHostCallbacks cb{};
    cb.host_ctx = host;
    cb.host_invoke = &host_invoke_trampoline;
    cb.test_reset = &test_reset_trampoline;
    return cb;
}

const detail::JsonValue* find_field(const detail::JsonObject& obj, const char* key) {
    auto it = obj.find(key);
    return it == obj.end() ? nullptr : &it->second;
}

std::string get_str(const detail::JsonObject& obj, const char* key, const std::string& def = {}) {
    if (const auto* v = find_field(obj, key)) {
        return v->as_string_or(def);
    }
    return def;
}

constexpr size_t kMaxModuleFileBytes = 4u * 1024u * 1024u;

bool is_safe_rel_module_path(const std::string& rel, std::string& err) {
    if (rel.empty()) {
        err = "empty module path";
        return false;
    }
    if (rel.find('\0') != std::string::npos) {
        err = "module path contains NUL byte";
        return false;
    }
    if (rel[0] == '/' || rel[0] == '\\') {
        err = "absolute module path forbidden: " + rel;
        return false;
    }
    if (rel.size() >= 2 && rel[1] == ':') {
        err = "drive-qualified module path forbidden: " + rel;
        return false;
    }
    std::filesystem::path p(rel);
    if (p.is_absolute()) {
        err = "absolute module path forbidden: " + rel;
        return false;
    }
    for (const auto& part : p) {
        if (part == "..") {
            err = "path traversal forbidden in module path: " + rel;
            return false;
        }
    }
    return true;
}

bool read_confined_file_bytes(
    const std::string& repo_root,
    const std::string& rel,
    std::string& out,
    std::string& err) {
    if (!is_safe_rel_module_path(rel, err)) {
        return false;
    }
    std::error_code ec;
    std::filesystem::path canon_root = std::filesystem::canonical(std::filesystem::path(repo_root), ec);
    if (ec) {
        err = "unable to resolve repo root '" + repo_root + "': " + ec.message();
        return false;
    }
    std::filesystem::path candidate = canon_root / std::filesystem::path(rel);
    std::filesystem::path canon_target = std::filesystem::canonical(candidate, ec);
    if (ec) {
        err = "unable to resolve module file '" + rel + "': " + ec.message();
        return false;
    }
    // Verify canonical target is strictly inside canonical repo_root (blocks symlink escapes).
    auto root_it = canon_root.begin();
    auto tgt_it = canon_target.begin();
    for (; root_it != canon_root.end(); ++root_it, ++tgt_it) {
        if (tgt_it == canon_target.end() || *root_it != *tgt_it) {
            err = "module path escapes repo root (symlink traversal refused): " + rel;
            return false;
        }
    }
    if (tgt_it == canon_target.end()) {
        err = "module path resolves to repo root directory: " + rel;
        return false;
    }
    if (!std::filesystem::is_regular_file(canon_target, ec) || ec) {
        err = "module path is not a regular file: " + rel;
        return false;
    }
    uintmax_t fsize = std::filesystem::file_size(canon_target, ec);
    if (ec) {
        err = "unable to stat module file '" + rel + "': " + ec.message();
        return false;
    }
    if (fsize > kMaxModuleFileBytes) {
        err = "module file exceeds 4 MiB limit: " + rel;
        return false;
    }
    std::ifstream in(canon_target, std::ios::in | std::ios::binary);
    if (!in.is_open()) {
        err = "unable to open file: " + rel;
        return false;
    }
    out.clear();
    out.reserve(static_cast<size_t>(fsize));
    char chunk[16384];
    while (in.read(chunk, sizeof(chunk)) || in.gcount() > 0) {
        size_t got = static_cast<size_t>(in.gcount());
        if (out.size() + got > kMaxModuleFileBytes) {
            err = "module file grew past 4 MiB limit while reading: " + rel;
            return false;
        }
        out.append(chunk, got);
        if (in.eof()) break;
    }
    if (in.bad()) {
        err = "I/O failure reading file: " + rel;
        return false;
    }
    return true;
}

uint64_t fnv1a_update(uint64_t h, const std::string& data) {
    for (unsigned char c : data) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ull;
    }
    return h;
}

std::string compute_modules_digest(const std::vector<ModuleSource>& mods) {
    uint64_t h = 14695981039346656037ull;
    size_t total = 0;
    for (const auto& m : mods) {
        h = fnv1a_update(h, m.name);
        h ^= 0xffu;
        h *= 1099511628211ull;
        h = fnv1a_update(h, m.source);
        h ^= 0xfeu;
        h *= 1099511628211ull;
        total += m.source.size();
    }
    return std::to_string(h) + ":" + std::to_string(mods.size()) + ":" + std::to_string(total);
}

CallOutcome eval_fn(
    const NexusViewsBundle* raw_bundle,
    CapabilityHost& caps,
    const std::string& mod_name,
    const std::string& fn_name,
    const std::string& args_json,
    const EvalLimits& limits) {
    CallOutcome out;
    if (!raw_bundle) {
        out.error = "no live bundle";
        return out;
    }
    NexusViewsCallResult res = nexus_views_bundle_call(
        raw_bundle,
        mod_name.c_str(),
        fn_name.c_str(),
        args_json.c_str(),
        to_ffi_limits(limits),
        make_callbacks(&caps));
    out.ok = (res.ok != 0);
    out.result_json = take_owned_str(res.result_json);
    out.error = take_owned_str(res.error);
    out.stats.steps = res.stats.steps;
    out.stats.duration_us = res.stats.duration_us;
    return out;
}

bool collect_surface_keys(
    const NexusViewsBundle* raw_bundle,
    CapabilityHost& sandbox,
    const std::string& surface_json,
    const std::string& source_tag,
    const EvalLimits& limits,
    std::vector<std::string>& out_keys,
    std::string& err) {
    std::string wrap = "[" + surface_json + "]";
    CallOutcome val_res =
        eval_fn(raw_bundle, sandbox, "game/views/ui_dsl.star", "validate_surface", wrap, limits);
    if (!val_res.ok) {
        err = source_tag + ": validate_surface failed: " + val_res.error;
        return false;
    }
    detail::JsonValue parsed_val;
    std::string jerr;
    if (!detail::parse_json(val_res.result_json, parsed_val, jerr) || !parsed_val.as_object()) {
        err = source_tag + ": invalid validate_surface return JSON: " + jerr;
        return false;
    }
    const auto* vobj = parsed_val.as_object();
    if (!find_field(*vobj, "ok") || !find_field(*vobj, "ok")->as_bool_or(false)) {
        err = source_tag + ": " + get_str(*vobj, "error", "surface validation refused");
        return false;
    }
    if (const auto* eph = find_field(*vobj, "ephemeral_keys"); eph && eph->as_array()) {
        for (const auto& item : *eph->as_array()) {
            if (const auto* ks = item.as_string()) {
                out_keys.push_back(*ks);
            }
        }
    }
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// CapabilityHost
// ---------------------------------------------------------------------------

CapabilityHost::CapabilityHost(bool dry_run) : dry_run_(dry_run) {}

void CapabilityHost::reset_all() {
    std::lock_guard<std::mutex> lock(mu_);
    records_.clear();
    injected_conflicts_.clear();
    streams_.clear();
    now_ms_ = 0;
    reserves_.clear();
    sessions_.clear();
    messages_.clear();
    traces_.clear();
}

void CapabilityHost::reset_dry_run_state() {
    if (!dry_run_) {
        return;
    }
    reset_all();
}

void CapabilityHost::set_store_value(
    const std::string& key, const detail::JsonValue& val, uint64_t version) {
    std::lock_guard<std::mutex> lock(mu_);
    records_[key] = std::make_pair(version, val);
}

std::vector<std::pair<std::string, std::pair<uint64_t, detail::JsonValue>>>
CapabilityHost::store_prefix_snapshot(const std::string& prefix) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<std::pair<std::string, std::pair<uint64_t, detail::JsonValue>>> out;
    for (const auto& kv : records_) {
        if (kv.first.compare(0, prefix.size(), prefix) == 0) {
            out.push_back(kv);
        }
    }
    return out;
}

std::vector<detail::JsonValue> CapabilityHost::traces() const {
    std::lock_guard<std::mutex> lock(mu_);
    return traces_;
}

bool CapabilityHost::dispatch(
    const std::string& capability, const std::string& args_json, std::string& out) {
    detail::JsonValue args;
    std::string perr;
    if (!detail::parse_json(args_json, args, perr) || !args.as_object()) {
        out = "invalid JSON arguments for capability '" + capability + "': " + perr;
        return false;
    }
    const auto& obj = *args.as_object();
    std::lock_guard<std::mutex> lock(mu_);

    if (capability == "store_reset") {
        records_.clear();
        injected_conflicts_.clear();
        streams_.clear();
        now_ms_ = 0;
        reserves_.clear();
        sessions_.clear();
        messages_.clear();
        traces_.clear();
        out = "true";
        return true;
    }

    if (capability == "store_get") {
        std::string key = get_str(obj, "key");
        auto it = records_.find(key);
        detail::JsonObject resp;
        if (it != records_.end()) {
            resp["exists"] = detail::JsonValue(true);
            resp["version"] = detail::JsonValue(static_cast<int64_t>(it->second.first));
            resp["value"] = it->second.second;
        } else {
            resp["exists"] = detail::JsonValue(false);
            resp["version"] = detail::JsonValue(static_cast<int64_t>(0));
            resp["value"] = detail::JsonValue(nullptr);
        }
        out = detail::json_dump(detail::JsonValue(std::move(resp)));
        return true;
    }

    if (capability == "store_prefix") {
        std::string prefix = get_str(obj, "prefix");
        detail::JsonArray arr;
        for (const auto& kv : records_) {
            if (kv.first.compare(0, prefix.size(), prefix) == 0) {
                detail::JsonObject item;
                item["key"] = detail::JsonValue(kv.first);
                item["version"] = detail::JsonValue(static_cast<int64_t>(kv.second.first));
                item["value"] = kv.second.second;
                arr.push_back(detail::JsonValue(std::move(item)));
            }
        }
        out = detail::json_dump(detail::JsonValue(std::move(arr)));
        return true;
    }

    if (capability == "store_inject_conflict") {
        injected_conflicts_.push_back(get_str(obj, "key"));
        out = "true";
        return true;
    }

    if (capability == "store_cas_tx") {
        const auto* exp_v = find_field(obj, "expected");
        const auto* wr_v = find_field(obj, "writes");
        if (!exp_v || !exp_v->as_object() || !wr_v || !wr_v->as_object()) {
            out = "store_cas_tx requires expected and writes dicts";
            return false;
        }
        const auto& exp_map = *exp_v->as_object();
        const auto& wr_map = *wr_v->as_object();

        if (!injected_conflicts_.empty()) {
            const std::string& inj = injected_conflicts_.front();
            if (exp_map.count(inj) || wr_map.count(inj)) {
                std::string conflict_key = injected_conflicts_.front();
                injected_conflicts_.pop_front();
                detail::JsonObject resp;
                resp["ok"] = detail::JsonValue(false);
                resp["conflict"] = detail::JsonValue(conflict_key);
                out = detail::json_dump(detail::JsonValue(std::move(resp)));
                return true;
            }
        }

        for (const auto& kv : exp_map) {
            uint64_t want = static_cast<uint64_t>(kv.second.as_int_or(0));
            auto it = records_.find(kv.first);
            uint64_t cur = (it != records_.end()) ? it->second.first : 0u;
            if (cur != want) {
                detail::JsonObject resp;
                resp["ok"] = detail::JsonValue(false);
                resp["conflict"] = detail::JsonValue(kv.first);
                out = detail::json_dump(detail::JsonValue(std::move(resp)));
                return true;
            }
        }

        detail::JsonObject new_vers;
        for (const auto& kv : wr_map) {
            auto it = records_.find(kv.first);
            uint64_t cur = (it != records_.end()) ? it->second.first : 0u;
            if (kv.second.is_null()) {
                records_.erase(kv.first);
                new_vers[kv.first] = detail::JsonValue(static_cast<int64_t>(0));
            } else {
                uint64_t next = cur + 1u;
                records_[kv.first] = std::make_pair(next, kv.second);
                new_vers[kv.first] = detail::JsonValue(static_cast<int64_t>(next));
            }
        }
        detail::JsonObject resp;
        resp["ok"] = detail::JsonValue(true);
        resp["versions"] = detail::JsonValue(std::move(new_vers));
        out = detail::json_dump(detail::JsonValue(std::move(resp)));
        return true;
    }

    if (capability == "edges_setup_stream") {
        std::string stream = get_str(obj, "stream");
        streams_[stream].base_sha = get_str(obj, "base_sha");
        out = "true";
        return true;
    }

    if (capability == "edges_setup_head") {
        std::string stream = get_str(obj, "stream");
        std::string branch = get_str(obj, "branch");
        std::string base_sha = get_str(obj, "base_sha");
        std::string head_sha = get_str(obj, "head_sha");
        std::string aname = get_str(obj, "author_name");
        std::string aemail = get_str(obj, "author_email");

        auto& st = streams_[stream];
        if (st.base_sha.empty()) {
            st.base_sha = base_sha;
        }
        st.branch_heads[branch].insert(head_sha);

        std::vector<std::string> paths;
        if (const auto* tp = find_field(obj, "touched_paths"); tp && tp->as_array()) {
            for (const auto& p : *tp->as_array()) {
                paths.push_back(p.as_string_or(""));
            }
        }
        st.diffs[{base_sha, head_sha}] = std::move(paths);
        st.authors[{base_sha, head_sha}] = {{aname, aemail}};

        if (const auto* go = find_field(obj, "gates_ok"); go && go->as_object()) {
            for (const auto& kv : *go->as_object()) {
                bool ok = kv.second.as_bool_or(false);
                std::string msg = ok ? "ok" : ("gate failed: " + kv.first);
                st.gates[{head_sha, kv.first}] = {ok, msg};
            }
        }
        out = "true";
        return true;
    }

    if (capability == "edges_set_conflict") {
        const auto* cv = find_field(obj, "conflict");
        streams_[get_str(obj, "stream")].force_conflict = cv ? cv->as_bool_or(false) : false;
        out = "true";
        return true;
    }

    if (capability == "edges_head_on_branch") {
        std::string stream = get_str(obj, "stream");
        std::string branch = get_str(obj, "branch");
        std::string head_sha = get_str(obj, "head_sha");
        auto sit = streams_.find(stream);
        bool ok = false;
        if (sit != streams_.end()) {
            auto bit = sit->second.branch_heads.find(branch);
            if (bit != sit->second.branch_heads.end()) {
                ok = bit->second.count(head_sha) > 0;
            }
        }
        out = ok ? "true" : "false";
        return true;
    }

    if (capability == "edges_diff_paths") {
        std::string stream = get_str(obj, "stream");
        std::string base_sha = get_str(obj, "base_sha");
        std::string head_sha = get_str(obj, "head_sha");
        detail::JsonArray arr;
        auto sit = streams_.find(stream);
        if (sit != streams_.end()) {
            auto dit = sit->second.diffs.find({base_sha, head_sha});
            if (dit != sit->second.diffs.end()) {
                for (const auto& p : dit->second) {
                    arr.push_back(detail::JsonValue(p));
                }
            }
        }
        out = detail::json_dump(detail::JsonValue(std::move(arr)));
        return true;
    }

    if (capability == "edges_check_authors") {
        std::string stream = get_str(obj, "stream");
        std::string base_sha = get_str(obj, "base_sha");
        std::string head_sha = get_str(obj, "head_sha");
        std::string wn = get_str(obj, "want_name");
        std::string we = get_str(obj, "want_email");
        bool ok = false;
        auto sit = streams_.find(stream);
        if (sit != streams_.end()) {
            auto ait = sit->second.authors.find({base_sha, head_sha});
            if (ait != sit->second.authors.end() && !ait->second.empty()) {
                ok = std::all_of(
                    ait->second.begin(),
                    ait->second.end(),
                    [&](const auto& pair) { return pair.first == wn && pair.second == we; });
            }
        }
        out = ok ? "true" : "false";
        return true;
    }

    if (capability == "edges_run_gate") {
        std::string stream = get_str(obj, "stream");
        std::string sha = get_str(obj, "sha");
        std::string cmd = get_str(obj, "cmd");
        bool ok = true;
        std::string msg = "ok";
        auto sit = streams_.find(stream);
        if (sit != streams_.end()) {
            auto git = sit->second.gates.find({sha, cmd});
            if (git != sit->second.gates.end()) {
                ok = git->second.first;
                msg = git->second.second;
            }
        }
        detail::JsonObject resp;
        resp["ok"] = detail::JsonValue(ok);
        resp["output"] = detail::JsonValue(msg);
        out = detail::json_dump(detail::JsonValue(std::move(resp)));
        return true;
    }

    if (capability == "edges_base_sha") {
        std::string stream = get_str(obj, "stream");
        auto sit = streams_.find(stream);
        std::string sha = (sit != streams_.end()) ? sit->second.base_sha : std::string{};
        out = detail::json_escape(sha);
        return true;
    }

    if (capability == "edges_fetch_and_merge") {
        std::string stream = get_str(obj, "stream");
        std::string expected_base = get_str(obj, "expected_base");
        std::string head_sha = get_str(obj, "head_sha");
        auto& st = streams_[stream];
        detail::JsonObject resp;
        if (!expected_base.empty() && st.base_sha != expected_base) {
            resp["ok"] = detail::JsonValue(false);
            resp["base_moved"] = detail::JsonValue(true);
            resp["new_base_sha"] = detail::JsonValue(st.base_sha);
            resp["merge_sha"] = detail::JsonValue(std::string{});
            resp["why"] = detail::JsonValue(std::string("origin base moved; re-run gates against moved base"));
            out = detail::json_dump(detail::JsonValue(std::move(resp)));
            return true;
        }
        if (st.force_conflict) {
            resp["ok"] = detail::JsonValue(false);
            resp["base_moved"] = detail::JsonValue(false);
            resp["new_base_sha"] = detail::JsonValue(st.base_sha);
            resp["merge_sha"] = detail::JsonValue(std::string{});
            resp["why"] = detail::JsonValue(std::string("merge conflict with base branch"));
            out = detail::json_dump(detail::JsonValue(std::move(resp)));
            return true;
        }
        std::string merge_sha = "deadbeef" + head_sha.substr(0, std::min<size_t>(32, head_sha.size()));
        st.base_sha = merge_sha;
        resp["ok"] = detail::JsonValue(true);
        resp["base_moved"] = detail::JsonValue(false);
        resp["new_base_sha"] = detail::JsonValue(merge_sha);
        resp["merge_sha"] = detail::JsonValue(merge_sha);
        resp["why"] = detail::JsonValue(std::string{});
        out = detail::json_dump(detail::JsonValue(std::move(resp)));
        return true;
    }

    if (capability == "jobs_now_ms") {
        out = std::to_string(now_ms_);
        return true;
    }

    if (capability == "jobs_set_now_ms") {
        const auto* mv = find_field(obj, "ms");
        now_ms_ = mv ? mv->as_int_or(0) : 0;
        out = "true";
        return true;
    }

    if (capability == "jobs_reserve_claim") {
        reserves_[get_str(obj, "seat")] = get_str(obj, "card_id");
        out = "true";
        return true;
    }

    if (capability == "jobs_reserve_release") {
        reserves_.erase(get_str(obj, "seat"));
        out = "true";
        return true;
    }

    if (capability == "jobs_active_reserves") {
        detail::JsonObject resp;
        for (const auto& kv : reserves_) {
            resp[kv.first] = detail::JsonValue(kv.second);
        }
        out = detail::json_dump(detail::JsonValue(std::move(resp)));
        return true;
    }

    if (capability == "bus_set_session") {
        std::string seat = get_str(obj, "seat");
        std::string session = get_str(obj, "session");
        if (session.empty()) {
            sessions_.erase(seat);
        } else {
            sessions_[seat] = session;
        }
        out = "true";
        return true;
    }

    if (capability == "bus_who") {
        auto it = sessions_.find(get_str(obj, "seat"));
        out = detail::json_escape(it != sessions_.end() ? it->second : std::string{});
        return true;
    }

    if (capability == "bus_send") {
        detail::JsonObject msg;
        msg["to"] = detail::JsonValue(get_str(obj, "to_seat"));
        msg["kind"] = detail::JsonValue(get_str(obj, "kind"));
        if (const auto* body = find_field(obj, "body")) {
            msg["body"] = *body;
        } else {
            msg["body"] = detail::JsonValue(nullptr);
        }
        messages_.push_back(detail::JsonValue(std::move(msg)));
        out = "true";
        return true;
    }

    if (capability == "bus_messages") {
        out = detail::json_dump(detail::JsonValue(messages_));
        return true;
    }

    if (capability == "trace_emit") {
        if (const auto* rec = find_field(obj, "rec")) {
            traces_.push_back(*rec);
        }
        out = "true";
        return true;
    }

    out = "unknown capability: " + capability;
    return false;
}

// ---------------------------------------------------------------------------
// CompiledBundle & ViewsHost
// ---------------------------------------------------------------------------

CompiledBundle::CompiledBundle(NexusViewsBundle* raw, size_t module_count, size_t test_count)
    : raw_(raw), module_count_(module_count), test_count_(test_count) {}

CompiledBundle::~CompiledBundle() {
    if (raw_) {
        nexus_views_bundle_free(raw_);
        raw_ = nullptr;
    }
}

ViewsHost::ViewsHost()
    : live_caps_(false),
      ui_layer_(detail::JsonValue(detail::JsonObject{})),
      ui_history_(detail::JsonValue(detail::JsonArray{})) {}

std::vector<std::string> ViewsHost::default_module_paths(
    bool include_sprint, const std::vector<std::string>& extra_rel_paths) {
    std::vector<std::string> mods = {
        "game/views/ui_dsl.star",
        "game/views/theme.star",
        "game/views/workspace.star",
        "game/views/fleet_app.star",
        "game/views/mail_app.star",
    };
    if (include_sprint) {
        std::vector<std::string> sprint = {
            "game/sprint/schema.star",
            "game/sprint/default.star",
            "game/sprint/playbook.star",
            "game/sprint/card_machine.star",
            "game/sprint/merge_queue.star",
            "game/sprint/run.star",
            "game/sprint/mcp_verbs.star",
            "game/sprint/dashboard.star",
        };
        mods.insert(mods.end(), sprint.begin(), sprint.end());
    }
    for (const auto& extra : extra_rel_paths) {
        mods.push_back(extra);
    }
    return mods;
}

CompileReport ViewsHost::load_from_sources(
    const std::vector<ModuleSource>& modules, EvalLimits limits, bool run_surface_smoke) {
    std::lock_guard<std::mutex> write_lock(write_mu_);
    return load_from_sources_locked(modules, limits, run_surface_smoke, nullptr);
}

CompileReport ViewsHost::load_from_sources_locked(
    const std::vector<ModuleSource>& modules,
    EvalLimits limits,
    bool run_surface_smoke,
    const std::string* new_digest) {
    CompileReport report;
    auto t0 = std::chrono::steady_clock::now();

    if (modules.empty()) {
        std::lock_guard<std::mutex> lock(mu_);
        ++rejected_reloads_;
        last_error_ = "bundle must contain at least one module";
        report.error = last_error_;
        report.generation = generation_;
        return report;
    }

    detail::JsonValue layer_copy;
    {
        std::lock_guard<std::mutex> lock(mu_);
        layer_copy = ui_layer_;
    }

    CapabilityHost sandbox(true);
    std::vector<NexusViewsModuleInput> ffi_inputs;
    ffi_inputs.reserve(modules.size());
    std::set<std::string> present_names;
    for (const auto& m : modules) {
        NexusViewsModuleInput in{};
        in.name = m.name.c_str();
        in.source = m.source.data();
        in.source_len = m.source.size();
        ffi_inputs.push_back(in);
        present_names.insert(m.name);
    }

    NexusViewsCompileResult comp = nexus_views_compile_bundle(
        ffi_inputs.data(), ffi_inputs.size(), to_ffi_limits(limits), make_callbacks(&sandbox));
    std::string comp_err = take_owned_str(comp.error);
    if (!comp.bundle || !comp_err.empty()) {
        if (comp.bundle) {
            nexus_views_bundle_free(comp.bundle);
        }
        auto t1 = std::chrono::steady_clock::now();
        report.compile_us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
        std::lock_guard<std::mutex> lock(mu_);
        ++rejected_reloads_;
        last_error_ = comp_err.empty() ? "unknown compile error" : comp_err;
        report.error = last_error_;
        report.generation = generation_;
        return report;
    }

    auto compiled = std::make_shared<CompiledBundle>(
        comp.bundle,
        nexus_views_bundle_module_count(comp.bundle),
        nexus_views_bundle_test_count(comp.bundle));

    detail::JsonValue resolved_theme(detail::JsonObject{});
    std::vector<std::string> collected_keys;

    if (present_names.count("game/views/theme.star") > 0) {
        std::string theme_args = "[" + detail::json_dump(layer_copy) + "]";
        CallOutcome tr =
            eval_fn(compiled->raw(), sandbox, "game/views/theme.star", "resolve_theme", theme_args, limits);
        std::string jerr;
        detail::JsonValue parsed_theme;
        if (!tr.ok || !detail::parse_json(tr.result_json, parsed_theme, jerr) || !parsed_theme.as_object()) {
            auto t1 = std::chrono::steady_clock::now();
            report.compile_us = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
            std::lock_guard<std::mutex> lock(mu_);
            ++rejected_reloads_;
            last_error_ = tr.ok ? ("resolve_theme invalid JSON: " + jerr) : tr.error;
            report.error = last_error_;
            report.generation = generation_;
            return report;
        }
        const auto& trobj = *parsed_theme.as_object();
        if (!find_field(trobj, "ok") || !find_field(trobj, "ok")->as_bool_or(false)) {
            auto t1 = std::chrono::steady_clock::now();
            report.compile_us = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
            std::lock_guard<std::mutex> lock(mu_);
            ++rejected_reloads_;
            last_error_ = get_str(trobj, "error", "resolve_theme refused");
            report.error = last_error_;
            report.generation = generation_;
            return report;
        }
        if (const auto* th = find_field(trobj, "theme")) {
            resolved_theme = *th;
        } else {
            resolved_theme = std::move(parsed_theme);
        }
    }

    if (run_surface_smoke && present_names.count("game/views/ui_dsl.star") > 0) {
        std::string smoke_err;
        if (present_names.count("game/views/fleet_app.star") > 0) {
            sandbox.reset_dry_run_state();
            CallOutcome r = eval_fn(
                compiled->raw(), sandbox, "game/views/fleet_app.star", "build_fleet_surface", "[]", limits);
            if (!r.ok || !collect_surface_keys(
                             compiled->raw(), sandbox, r.result_json, "fleet_app", limits, collected_keys, smoke_err)) {
                auto t1 = std::chrono::steady_clock::now();
                report.compile_us = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
                std::lock_guard<std::mutex> lock(mu_);
                ++rejected_reloads_;
                last_error_ = smoke_err.empty() ? r.error : smoke_err;
                report.error = last_error_;
                report.generation = generation_;
                return report;
            }
        }
        if (present_names.count("game/views/mail_app.star") > 0) {
            sandbox.reset_dry_run_state();
            CallOutcome r = eval_fn(
                compiled->raw(), sandbox, "game/views/mail_app.star", "build_mail_surface", "[]", limits);
            if (!r.ok || !collect_surface_keys(
                             compiled->raw(), sandbox, r.result_json, "mail_app", limits, collected_keys, smoke_err)) {
                auto t1 = std::chrono::steady_clock::now();
                report.compile_us = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
                std::lock_guard<std::mutex> lock(mu_);
                ++rejected_reloads_;
                last_error_ = smoke_err.empty() ? r.error : smoke_err;
                report.error = last_error_;
                report.generation = generation_;
                return report;
            }
        }
        if (present_names.count("game/views/workspace.star") > 0) {
            sandbox.reset_dry_run_state();
            CallOutcome r = eval_fn(
                compiled->raw(),
                sandbox,
                "game/views/workspace.star",
                "render_workspace",
                "[{\"idiom\": \"desktop\", \"tabs\": []}]",
                limits);
            if (!r.ok || !collect_surface_keys(
                             compiled->raw(), sandbox, r.result_json, "workspace", limits, collected_keys, smoke_err)) {
                auto t1 = std::chrono::steady_clock::now();
                report.compile_us = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
                std::lock_guard<std::mutex> lock(mu_);
                ++rejected_reloads_;
                last_error_ = smoke_err.empty() ? r.error : smoke_err;
                report.error = last_error_;
                report.generation = generation_;
                return report;
            }
        }
        if (present_names.count("game/sprint/dashboard.star") > 0) {
            sandbox.reset_dry_run_state();
            CallOutcome r = eval_fn(
                compiled->raw(),
                sandbox,
                "game/sprint/dashboard.star",
                "build_sprint_dashboard",
                "[]",
                limits);
            if (!r.ok || !collect_surface_keys(
                             compiled->raw(),
                             sandbox,
                             r.result_json,
                             "sprint_dashboard",
                             limits,
                             collected_keys,
                             smoke_err)) {
                auto t1 = std::chrono::steady_clock::now();
                report.compile_us = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
                std::lock_guard<std::mutex> lock(mu_);
                ++rejected_reloads_;
                last_error_ = smoke_err.empty() ? r.error : smoke_err;
                report.error = last_error_;
                report.generation = generation_;
                return report;
            }
        }
    }

    std::sort(collected_keys.begin(), collected_keys.end());
    collected_keys.erase(std::unique(collected_keys.begin(), collected_keys.end()), collected_keys.end());

    auto t1 = std::chrono::steady_clock::now();
    report.compile_us = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());

    std::lock_guard<std::mutex> lock(mu_);
    ++generation_;
    auto next_snap = std::make_shared<LiveSnapshot>();
    next_snap->generation = generation_;
    next_snap->bundle = compiled;
    next_snap->known_keys = collected_keys;
    next_snap->resolved_theme = resolved_theme;
    next_snap->ui_layer = ui_layer_;
    live_ = next_snap;
    last_error_.clear();
    if (new_digest) {
        last_digest_ = *new_digest;
    }

    // Retain ephemeral state for surviving keys and prune keys absent in the updated bundle.
    if (!collected_keys.empty()) {
        std::set<std::string> keep(collected_keys.begin(), collected_keys.end());
        for (auto it = ephemeral_.begin(); it != ephemeral_.end();) {
            if (keep.count(it->first) == 0) {
                it = ephemeral_.erase(it);
            } else {
                it->second.generation = generation_;
                ++it;
            }
        }
    }

    report.ok = true;
    report.generation = generation_;
    report.module_count = compiled->module_count();
    report.test_count = compiled->test_count();
    report.known_keys = collected_keys;
    return report;
}

CompileReport ViewsHost::load_from_directory(
    const std::string& repo_root,
    bool include_sprint,
    const std::vector<std::string>& extra_rel_paths,
    EvalLimits limits) {
    std::lock_guard<std::mutex> write_lock(write_mu_);
    auto rels = default_module_paths(include_sprint, extra_rel_paths);
    std::vector<ModuleSource> mods;
    mods.reserve(rels.size());
    for (const auto& rel : rels) {
        std::string bytes;
        std::string rerr;
        if (!read_confined_file_bytes(repo_root, rel, bytes, rerr)) {
            std::lock_guard<std::mutex> lock(mu_);
            ++rejected_reloads_;
            last_error_ = rerr;
            CompileReport rep;
            rep.generation = generation_;
            rep.error = rerr;
            return rep;
        }
        mods.push_back(ModuleSource{rel, std::move(bytes)});
    }
    std::string digest = compute_modules_digest(mods);
    return load_from_sources_locked(mods, limits, true, &digest);
}

CompileReport ViewsHost::reload_if_changed(
    const std::string& repo_root,
    bool include_sprint,
    bool* did_reload,
    const std::vector<std::string>& extra_rel_paths,
    EvalLimits limits) {
    std::lock_guard<std::mutex> write_lock(write_mu_);
    if (did_reload) {
        *did_reload = false;
    }
    auto rels = default_module_paths(include_sprint, extra_rel_paths);
    std::vector<ModuleSource> mods;
    mods.reserve(rels.size());
    for (const auto& rel : rels) {
        std::string bytes;
        std::string rerr;
        if (!read_confined_file_bytes(repo_root, rel, bytes, rerr)) {
            std::lock_guard<std::mutex> lock(mu_);
            ++rejected_reloads_;
            last_error_ = rerr;
            CompileReport rep;
            rep.generation = generation_;
            rep.error = rerr;
            return rep;
        }
        mods.push_back(ModuleSource{rel, std::move(bytes)});
    }
    std::string digest = compute_modules_digest(mods);
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (live_ && digest == last_digest_) {
            CompileReport rep;
            rep.ok = true;
            rep.generation = generation_;
            rep.module_count = live_->bundle ? live_->bundle->module_count() : 0;
            rep.test_count = live_->bundle ? live_->bundle->test_count() : 0;
            rep.known_keys = live_->known_keys;
            return rep;
        }
    }
    if (did_reload) {
        *did_reload = true;
    }
    return load_from_sources_locked(mods, limits, true, &digest);
}

std::shared_ptr<const LiveSnapshot> ViewsHost::snapshot() const {
    std::lock_guard<std::mutex> lock(mu_);
    return live_;
}

uint64_t ViewsHost::live_generation() const {
    std::lock_guard<std::mutex> lock(mu_);
    return generation_;
}

uint64_t ViewsHost::rejected_reloads() const {
    std::lock_guard<std::mutex> lock(mu_);
    return rejected_reloads_;
}

std::string ViewsHost::last_error() const {
    std::lock_guard<std::mutex> lock(mu_);
    return last_error_;
}

CallOutcome ViewsHost::call(
    const std::string& module_name,
    const std::string& fn_name,
    const std::string& args_json,
    EvalLimits limits) const {
    auto snap = snapshot();
    if (!snap || !snap->bundle) {
        CallOutcome out;
        out.error = "no live Views bundle loaded";
        return out;
    }
    return call_snapshot(*snap, module_name, fn_name, args_json, limits);
}

CallOutcome ViewsHost::call_snapshot(
    const LiveSnapshot& snap,
    const std::string& module_name,
    const std::string& fn_name,
    const std::string& args_json,
    EvalLimits limits) const {
    CapabilityHost& caps = const_cast<CapabilityHost&>(live_caps_);
    CallOutcome out =
        eval_fn(snap.bundle ? snap.bundle->raw() : nullptr, caps, module_name, fn_name, args_json, limits);
    out.generation = snap.generation;
    return out;
}

LayerOpOutcome ViewsHost::apply_ui_layer_op(
    const std::string& op,
    const std::string& key,
    const detail::JsonValue& value,
    const std::string& actor,
    const std::string& reason,
    int64_t now_ms,
    EvalLimits limits) {
    std::lock_guard<std::mutex> write_lock(write_mu_);
    LayerOpOutcome outcome;
    std::shared_ptr<const LiveSnapshot> snap;
    detail::JsonValue cur_layer;
    detail::JsonValue cur_hist;
    {
        std::lock_guard<std::mutex> lock(mu_);
        snap = live_;
        cur_layer = ui_layer_;
        cur_hist = ui_history_;
        outcome.generation = generation_;
        outcome.layer = cur_layer;
    }
    if (!snap || !snap->bundle) {
        outcome.error = "no live Views bundle loaded";
        return outcome;
    }
    detail::JsonArray args_arr = {
        cur_layer,
        cur_hist,
        detail::JsonValue(op),
        detail::JsonValue(key),
        value,
        detail::JsonValue(actor),
        detail::JsonValue(reason),
        detail::JsonValue(now_ms),
    };
    CapabilityHost sandbox(true);
    CallOutcome res = eval_fn(
        snap->bundle->raw(),
        sandbox,
        "game/views/theme.star",
        "apply_layer_op",
        detail::json_dump(detail::JsonValue(std::move(args_arr))),
        limits);
    if (!res.ok) {
        outcome.error = res.error;
        return outcome;
    }
    detail::JsonValue parsed;
    std::string jerr;
    if (!detail::parse_json(res.result_json, parsed, jerr) || !parsed.as_object()) {
        outcome.error = "invalid apply_layer_op return JSON: " + jerr;
        return outcome;
    }
    const auto& robj = *parsed.as_object();
    if (!find_field(robj, "ok") || !find_field(robj, "ok")->as_bool_or(false)) {
        outcome.error = get_str(robj, "error", "layer op refused");
        return outcome;
    }
    const auto* next_layer_ptr = find_field(robj, "layer");
    const auto* next_hist_ptr = find_field(robj, "history");
    detail::JsonValue next_layer = next_layer_ptr ? *next_layer_ptr : cur_layer;
    detail::JsonValue next_hist = next_hist_ptr ? *next_hist_ptr : cur_hist;
    detail::JsonValue next_theme = snap->resolved_theme;
    if (const auto* th = find_field(robj, "theme")) {
        next_theme = *th;
    } else {
        CallOutcome tr = eval_fn(
            snap->bundle->raw(),
            sandbox,
            "game/views/theme.star",
            "resolve_theme",
            "[" + detail::json_dump(next_layer) + "]",
            limits);
        detail::JsonValue pt;
        std::string tjerr;
        if (tr.ok && detail::parse_json(tr.result_json, pt, tjerr) && pt.as_object()) {
            if (const auto* th2 = find_field(*pt.as_object(), "theme")) {
                next_theme = *th2;
            }
        }
    }

    std::lock_guard<std::mutex> lock(mu_);
    ui_layer_ = std::move(next_layer);
    ui_history_ = std::move(next_hist);
    ++generation_;
    auto next_snap = std::make_shared<LiveSnapshot>();
    next_snap->generation = generation_;
    next_snap->bundle = snap->bundle;
    next_snap->known_keys = snap->known_keys;
    next_snap->ui_layer = ui_layer_;
    next_snap->resolved_theme = std::move(next_theme);
    live_ = next_snap;

    outcome.ok = true;
    outcome.layer = ui_layer_;
    outcome.resolved_theme = next_snap->resolved_theme;
    outcome.generation = generation_;
    return outcome;
}

void ViewsHost::set_ephemeral(const std::string& key, EphemeralWidgetState state) {
    std::lock_guard<std::mutex> lock(mu_);
    state.generation = generation_;
    ephemeral_[key] = std::move(state);
}

bool ViewsHost::get_ephemeral(const std::string& key, EphemeralWidgetState& out) const {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = ephemeral_.find(key);
    if (it == ephemeral_.end()) {
        return false;
    }
    out = it->second;
    return true;
}

std::vector<std::string> ViewsHost::ephemeral_keys() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<std::string> out;
    out.reserve(ephemeral_.size());
    for (const auto& kv : ephemeral_) {
        out.push_back(kv.first);
    }
    return out;
}

} // namespace nexus::views
