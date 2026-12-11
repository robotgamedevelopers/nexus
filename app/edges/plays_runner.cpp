#include "edges/edges.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace nexus::app::edges {

namespace {

std::string json_esc(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out += c; break;
        }
    }
    out += "\"";
    return out;
}

bool ci_eq(std::string_view a, std::string_view lower_b) noexcept {
    if (a.size() != lower_b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(a[i]);
        const char lc = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
        if (lc != lower_b[i]) return false;
    }
    return true;
}

bool is_forbidden_ansible_extra_var_key(std::string_view key) noexcept {
    if (key.empty() || key.size() > 128) return true;
    for (char ch : key) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20u || c == 0x7Fu || c == ' ' || c == '\t' || c == '=') return true;
    }
    if (key.size() >= 8 && ci_eq(key.substr(0, 8), "ansible_")) return true;
    return ci_eq(key, "hostvars") || ci_eq(key, "groups") || ci_eq(key, "group_names") ||
           ci_eq(key, "inventory_hostname") || ci_eq(key, "inventory_hostname_short");
}

bool contains_jinja_template(std::string_view val) noexcept {
    return val.find("{{") != std::string_view::npos ||
           val.find("{%") != std::string_view::npos ||
           val.find("{#") != std::string_view::npos;
}

bool is_safe_limit_host_token(std::string_view tok) noexcept {
    if (tok.empty() || tok[0] == '-' || tok[0] == '@') return false;
    for (char ch : tok) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c <= 0x20u || c == 0x7Fu || c == ',' || c == ';' || c == '@' ||
            c == '*' || c == '!' || c == '&' || c == '~' || c == ':' || c == '[' || c == ']') {
            return false;
        }
    }
    return true;
}

bool caller_authorized_for_run(const CallerIdentity& caller, const PlayRunResult& rec) noexcept {
    if (caller.is_admin) return true;
    return !rec.owner_principal.empty() && caller.principal == rec.owner_principal;
}

std::string fingerprint_spec(const PlaySpec& spec, const std::vector<FleetHostRecord>& resolved_hosts) {
    std::ostringstream oss;
    oss << spec.playbook_repo_dir << "|" << spec.playbook_path << "|" << (spec.check_mode ? "1" : "0") << "|";
    for (const FleetHostRecord& h : resolved_hosts) {
        oss << h.name << ":" << h.ansible_host << ":" << h.ansible_user << ":" << h.ssh_port << ":"
            << access_domain_name(h.domain) << ";";
    }
    oss << "|";
    for (const auto& kv : spec.extra_vars) oss << kv.first << "=" << kv.second << ";";
    oss << "|";
    for (const std::string& lim : spec.limit_hosts) oss << lim << ",";
    const std::string raw = oss.str();
    std::uint64_t h = 14695981039346656037ull;
    for (char ch : raw) {
        h ^= static_cast<unsigned char>(ch);
        h *= 1099511628211ull;
    }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

std::string build_ssh_common_args(const std::vector<std::string>& opts) {
    std::string out;
    for (std::size_t i = 0; i < opts.size(); ++i) {
        if (i > 0) out += " ";
        out += "-o " + opts[i];
    }
    return out;
}

std::string build_inventory_json(const std::vector<FleetHostRecord>& hosts, const std::vector<std::string>& ssh_opts,
                                 const std::string& pinned_ssh_bin) {
    std::vector<std::string> group_names;
    for (const FleetHostRecord& h : hosts) {
        for (const std::string& g : h.groups) {
            if (std::find(group_names.begin(), group_names.end(), g) == group_names.end()) {
                group_names.push_back(g);
            }
        }
    }
    const std::string common_args = build_ssh_common_args(ssh_opts);
    std::ostringstream oss;
    oss << "{\"_meta\":{\"hostvars\":{";
    for (std::size_t i = 0; i < hosts.size(); ++i) {
        const FleetHostRecord& h = hosts[i];
        if (i > 0) oss << ",";
        oss << json_esc(h.name) << ":{"
            << "\"ansible_host\":" << json_esc(h.ansible_host) << ","
            << "\"ansible_user\":" << json_esc(h.ansible_user) << ","
            << "\"ansible_port\":" << h.ssh_port << ","
            << "\"ansible_ssh_executable\":" << json_esc(pinned_ssh_bin) << ","
            << "\"ansible_ssh_common_args\":" << json_esc(common_args);
        if (!h.identity_key_path.empty()) {
            oss << ",\"ansible_ssh_private_key_file\":" << json_esc(h.identity_key_path);
        }
        oss << "}";
    }
    oss << "}},\"all\":{\"hosts\":[";
    for (std::size_t i = 0; i < hosts.size(); ++i) {
        if (i > 0) oss << ",";
        oss << json_esc(hosts[i].name);
    }
    oss << "]}";
    for (const std::string& g : group_names) {
        oss << "," << json_esc(g) << ":{\"hosts\":[";
        bool first = true;
        for (const FleetHostRecord& h : hosts) {
            if (std::find(h.groups.begin(), h.groups.end(), g) != h.groups.end()) {
                if (!first) oss << ",";
                oss << json_esc(h.name);
                first = false;
            }
        }
        oss << "]}";
    }
    oss << "}\n";
    return oss.str();
}

// Strictly ASCII identifier `^[A-Za-z_][A-Za-z0-9_]*$` — rejects Unicode line breaks (U+0085, U+2028, U+2029),
// YAML mapping separators (`:`), whitespace, quotes, and non-ASCII bytes.
bool is_valid_extra_var_key(std::string_view key) {
    if (key.empty()) return false;
    const unsigned char c0 = static_cast<unsigned char>(key[0]);
    if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') || c0 == '_')) return false;
    for (std::size_t i = 1; i < key.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(key[i]);
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

// Validates RFC 3629 UTF-8 and refuses C1 controls (U+0080..U+009F) and U+FFFE/U+FFFF noncharacters.
bool validate_extra_var_value(std::string_view val, std::string& out_why) {
    for (std::size_t i = 0; i < val.size();) {
        const unsigned char b0 = static_cast<unsigned char>(val[i]);
        std::uint32_t cp = 0;
        std::size_t len = 0;
        if (b0 <= 0x7Fu) {
            cp = b0;
            len = 1;
        } else if ((b0 & 0xE0u) == 0xC0u) {
            if (b0 < 0xC2u || i + 1 >= val.size()) {
                out_why = "malformed UTF-8";
                return false;
            }
            const unsigned char b1 = static_cast<unsigned char>(val[i + 1]);
            if ((b1 & 0xC0u) != 0x80u) {
                out_why = "malformed UTF-8";
                return false;
            }
            cp = (static_cast<std::uint32_t>(b0 & 0x1Fu) << 6u) | static_cast<std::uint32_t>(b1 & 0x3Fu);
            len = 2;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            if (i + 2 >= val.size()) {
                out_why = "malformed UTF-8";
                return false;
            }
            const unsigned char b1 = static_cast<unsigned char>(val[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(val[i + 2]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u ||
                (b0 == 0xE0u && b1 < 0xA0u) || (b0 == 0xEDu && b1 >= 0xA0u)) {
                out_why = "malformed UTF-8";
                return false;
            }
            cp = (static_cast<std::uint32_t>(b0 & 0x0Fu) << 12u) |
                 (static_cast<std::uint32_t>(b1 & 0x3Fu) << 6u) |
                 static_cast<std::uint32_t>(b2 & 0x3Fu);
            len = 3;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            if (b0 > 0xF4u || i + 3 >= val.size()) {
                out_why = "malformed UTF-8";
                return false;
            }
            const unsigned char b1 = static_cast<unsigned char>(val[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(val[i + 2]);
            const unsigned char b3 = static_cast<unsigned char>(val[i + 3]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u ||
                (b0 == 0xF0u && b1 < 0x90u) || (b0 == 0xF4u && b1 > 0x8Fu)) {
                out_why = "malformed UTF-8";
                return false;
            }
            cp = (static_cast<std::uint32_t>(b0 & 0x07u) << 18u) |
                 (static_cast<std::uint32_t>(b1 & 0x3Fu) << 12u) |
                 (static_cast<std::uint32_t>(b2 & 0x3Fu) << 6u) |
                 static_cast<std::uint32_t>(b3 & 0x3Fu);
            len = 4;
        } else {
            out_why = "malformed UTF-8";
            return false;
        }

        if (cp >= 0x80u && cp <= 0x9Fu) {
            out_why = "C1 control character (U+0080..U+009F) forbidden";
            return false;
        }
        if (cp == 0xFFFEu || cp == 0xFFFFu) {
            out_why = "noncharacter U+FFFE/U+FFFF forbidden";
            return false;
        }
        i += len;
    }
    return true;
}


std::string yaml_double_quote(std::string_view v) {
    std::string out;
    out.reserve(v.size() + 2);
    out.push_back('"');
    for (std::size_t i = 0; i < v.size(); ) {
        const unsigned char c = static_cast<unsigned char>(v[i]);
        // Escape YAML Unicode line-break characters so PyYAML never folds U+0085/U+2028/U+2029.
        if (c == 0xC2u && i + 1 < v.size() && static_cast<unsigned char>(v[i + 1]) == 0x85u) {
            out += "\\u0085";
            i += 2;
        } else if (c == 0xE2u && i + 2 < v.size() && static_cast<unsigned char>(v[i + 1]) == 0x80u &&
                   static_cast<unsigned char>(v[i + 2]) == 0xA8u) {
            out += "\\u2028";
            i += 3;
        } else if (c == 0xE2u && i + 2 < v.size() && static_cast<unsigned char>(v[i + 1]) == 0x80u &&
                   static_cast<unsigned char>(v[i + 2]) == 0xA9u) {
            out += "\\u2029";
            i += 3;
        } else if (c == '\\') {
            out += "\\\\";
            ++i;
        } else if (c == '"') {
            out += "\\\"";
            ++i;
        } else if (c == '\n') {
            out += "\\n";
            ++i;
        } else if (c == '\r') {
            out += "\\r";
            ++i;
        } else if (c == '\t') {
            out += "\\t";
            ++i;
        } else if (c < 0x20u || c == 0x7Fu) {
            char buf[5];
            std::snprintf(buf, sizeof buf, "\\x%02x", static_cast<unsigned>(c));
            out += buf;
            ++i;
        } else {
            out.push_back(static_cast<char>(c));
            ++i;
        }
    }
    out.push_back('"');
    return out;
}

// Write extra-vars as YAML with double-quoted keys and every value tagged `!unsafe` so Ansible never evaluates
// Jinja templates (defense-in-depth alongside rejecting Jinja delimiters, closing split-`{{` bypasses too).
std::string build_vars_yaml(const std::vector<std::pair<std::string, std::string>>& vars) {
    std::ostringstream oss;
    oss << "---\n";
    if (vars.empty()) {
        oss << "{}\n";
        return oss.str();
    }
    for (const auto& kv : vars) {
        oss << yaml_double_quote(kv.first) << ": !unsafe " << yaml_double_quote(kv.second) << "\n";
    }
    return oss.str();
}

}  // namespace

Status MemoryPlayRunStore::load_all(std::vector<PlayRunResult>& out) {
    out = records_;
    return Status{};
}

Status MemoryPlayRunStore::upsert(const PlayRunResult& rec) {
    for (PlayRunResult& r : records_) {
        if (r.run_id == rec.run_id) {
            r = rec;
            return Status{};
        }
    }
    records_.push_back(rec);
    return Status{};
}

PlaysRunner::PlaysRunner(JobManager& jobs, GitEngine& git, Clock& clock, AuditLog& audit, PlaysConfig cfg,
                         PlayRunStore* store, const Redactor* redactor)
    : jobs_(jobs), git_(git), clock_(clock), audit_(audit), cfg_(std::move(cfg)),
      store_(store != nullptr ? store : &fallback_store_),
      redactor_(redactor != nullptr ? redactor : &owned_redactor_) {}

Status PlaysRunner::load() {
    Status ls = store_->load_all(runs_);
    if (!ls.ok()) return ls;
    // Reconcile stale in-flight "running" records left by a crash/restart so they never stick forever.
    for (PlayRunResult& r : runs_) {
        if (r.state == "running") {
            r.state = "interrupted";
            r.reason = "plays: interrupted by restart";
            Status us = store_->upsert(r);
            if (!us.ok()) return us;
        }
    }
    return Status{};
}

PlayRunResult* PlaysRunner::find_run(const std::string& run_id) {
    for (PlayRunResult& r : runs_) if (r.run_id == run_id) return &r;
    return nullptr;
}

const PlayRunResult* PlaysRunner::find_run(const std::string& run_id) const {
    for (const PlayRunResult& r : runs_) if (r.run_id == run_id) return &r;
    return nullptr;
}

Status PlaysRunner::run(const PlaySpec& spec, PlayRunResult& out) {
    out = PlayRunResult{};
    if (spec.run_id.empty() || !is_safe_git_ref(spec.run_id) ||
        !is_absolute_executable_path(cfg_.ansible_playbook_bin) ||
        !is_absolute_executable_path(cfg_.pinned_ssh_bin) ||
        !is_absolute_executable_path(spec.playbook_repo_dir) ||
        !is_safe_rel_path(spec.playbook_path) ||
        !is_absolute_executable_path(spec.scratch_dir) ||
        spec.hosts.empty()) {
        return Status{Code::invalid, 0, "plays: invalid spec or unpinned ansible_playbook_bin/ssh"};
    }
    if (cfg_.wall.admin_unwalled || cfg_.wall.profile_id.empty()) {
        return Status{Code::invalid, 0, "plays: non-admin WallSpec.profile_id required"};
    }
    std::string ssh_why;
    if (!validate_pq_ssh_policy(cfg_.ssh_policy, ssh_why)) {
        (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:pq-ssh:" + spec.run_id,
                      "refused", ssh_why);
        return Status{Code::invalid, 0, ssh_why};
    }
    // security.md H12: resolve hosts against authoritative host_registry when configured so
    // caller-supplied domains/endpoints cannot bypass domain ownership checks.
    std::vector<FleetHostRecord> resolved_hosts;
    resolved_hosts.reserve(spec.hosts.size());
    const bool use_registry = !cfg_.host_registry.empty() || cfg_.require_registered_hosts;
    for (const FleetHostRecord& h : spec.hosts) {
        if (use_registry) {
            const auto it = cfg_.host_registry.find(h.name);
            if (it == cfg_.host_registry.end()) {
                (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:host:" + h.name,
                              "refused", "unregistered host");
                return Status{Code::invalid, 0, "plays: host '" + h.name + "' is not in authoritative host_registry"};
            }
            resolved_hosts.push_back(it->second);
        } else {
            resolved_hosts.push_back(h);
        }
    }
    for (const FleetHostRecord& h : resolved_hosts) {
        if (h.domain == AccessDomain::mas && spec.caller.owner != AiOwner::glenn) {
            (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:host:" + h.name,
                          "refused", "non-glenn owner denied mas host");
            return Status{Code::invalid, 0, "plays: robot/patrick caller denied mas host '" + h.name + "'"};
        }
    }
    for (const std::string& lim : spec.limit_hosts) {
        if (!is_safe_limit_host_token(lim)) {
            (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:limit:" + lim,
                          "refused", "invalid limit_hosts token");
            return Status{Code::invalid, 0, "plays: invalid limit_hosts entry"};
        }
    }
    for (const auto& kv : spec.extra_vars) {
        if (!is_valid_extra_var_key(kv.first)) {
            (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:extra_vars:invalid_key",
                          "refused", "invalid extra_vars key");
            return Status{Code::invalid, 0, "plays: extra_vars key must match ^[A-Za-z_][A-Za-z0-9_]*$"};
        }
        if (is_forbidden_ansible_extra_var_key(kv.first)) {
            (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:extra_vars:" + kv.first,
                          "refused", "ansible control variable forbidden");
            return Status{Code::invalid, 0, "plays: ansible control variable forbidden in extra_vars: " + kv.first};
        }
        if (contains_jinja_template(kv.second)) {
            (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:extra_vars:" + kv.first,
                          "refused", "jinja template forbidden");
            return Status{Code::invalid, 0, "plays: Jinja template expressions forbidden in extra_vars: " + kv.first};
        }
        if (Redactor::contains_secret_shape(kv.second)) {
            (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:extra_vars:" + kv.first,
                          "refused", "raw secret forbidden");
            return Status{Code::invalid, 0, "plays: raw secret values forbidden in extra_vars"};
        }
        std::string val_why;
        if (!validate_extra_var_value(kv.second, val_why)) {
            (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:extra_vars:" + kv.first,
                          "refused", val_why);
            return Status{Code::invalid, 0,
                          "plays: extra_vars value for '" + kv.first + "' rejected: " + val_why};
        }
    }

    const std::string fp = fingerprint_spec(spec, resolved_hosts);
    if (const PlayRunResult* prev = find_run(spec.run_id)) {
        if (!caller_authorized_for_run(spec.caller, *prev)) {
            (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:replay:" + spec.run_id,
                          "refused", "caller not authorized for run");
            return Status{Code::invalid, 0,
                          "plays: caller '" + spec.caller.principal + "' is not authorized to replay run '" +
                              spec.run_id + "'"};
        }
        if (prev->spec_fingerprint != fp) {
            (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:runId:" + spec.run_id,
                          "refused", "conflicting spec");
            return Status{Code::exists, 0, "plays: run_id '" + spec.run_id + "' already exists with different spec"};
        }
        out = *prev;
        out.idempotent_replay = true;
        (void)audit_.record(AuditKind::job_spawn, spec.caller.principal, "edge:plays:" + spec.run_id, "replayed");
        return Status{};
    }

    std::string head40;
    if (spec.require_clean_git) {
        std::vector<std::string> dirty;
        Status ds = git_.dirty_files(spec.caller, spec.playbook_repo_dir, dirty);
        if (!ds.ok()) return ds;
        if (!dirty.empty()) {
            (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:git-clean:" + spec.run_id,
                          "refused", dirty[0]);
            return Status{Code::invalid, 0, "plays: playbook tree has uncommitted changes (" + dirty[0] + ")"};
        }
        Status hs = git_.head_sha(spec.caller, spec.playbook_repo_dir, head40);
        if (!hs.ok()) return hs;
    }

    Status mk = core::platform::durable_make_directory(spec.scratch_dir);
    if (!mk.ok()) return mk;

    std::vector<std::string> ssh_opts;
    Status os = build_pq_ssh_options(cfg_.ssh_policy, {}, ssh_opts);
    if (!os.ok()) return os;

    const std::string inv_path = spec.scratch_dir + "/inv-" + spec.run_id + ".json";
    const std::string vars_path = spec.scratch_dir + "/vars-" + spec.run_id + ".yml";
    const std::string inv_json = build_inventory_json(resolved_hosts, ssh_opts, cfg_.pinned_ssh_bin);
    const std::string vars_yaml = build_vars_yaml(spec.extra_vars);

    Status ws = core::platform::durable_replace(inv_path, inv_json.data(), inv_json.size(), false);
    if (!ws.ok()) return ws;
    ws = core::platform::durable_replace(vars_path, vars_yaml.data(), vars_yaml.size(), false);
    if (!ws.ok()) return ws;

    std::vector<std::string> argv = {
        cfg_.ansible_playbook_bin,
        "-i", inv_path,
        spec.playbook_repo_dir + "/" + spec.playbook_path,
        "-e", "@" + vars_path,
    };
    if (spec.check_mode) {
        argv.push_back("--check");
        argv.push_back("--diff");
    }
    if (!spec.limit_hosts.empty()) {
        std::string joined;
        for (std::size_t i = 0; i < spec.limit_hosts.size(); ++i) {
            if (i > 0) joined += ",";
            joined += spec.limit_hosts[i];
        }
        argv.push_back("--limit");
        argv.push_back(joined);
    }

    WallSpec wall = cfg_.wall;
    wall.admin_unwalled = false;
    wall.ro_paths.push_back(spec.playbook_repo_dir);
    wall.rw_paths.push_back(spec.scratch_dir);

    const std::vector<std::string> env = {
        "HOME=" + spec.scratch_dir,
        "PATH=/usr/bin:/bin",
        "ANSIBLE_HOST_KEY_CHECKING=True",
        "ANSIBLE_LOCAL_TEMP=" + spec.scratch_dir,
        "ANSIBLE_SSH_EXECUTABLE=" + cfg_.pinned_ssh_bin,
    };

    out.run_id = spec.run_id;
    out.spec_fingerprint = fp;
    out.owner_principal = spec.caller.principal;
    out.owner = spec.caller.owner;
    out.check_mode = spec.check_mode;
    out.playbook_head_sha = head40;
    out.inventory_path = inv_path;
    out.state = "running";
    out.reason = "running";

    // fable-whole.md M22: persist the run record BEFORE spawning the playbook so crash recovery
    // and idempotency observe in-flight runs.
    runs_.push_back(out);
    Status pre_ss = store_->upsert(out);
    if (!pre_ss.ok()) {
        runs_.pop_back();
        return pre_ss;
    }

    const std::int64_t deadline = spec.deadline_seconds > 0 ? spec.deadline_seconds : cfg_.default_deadline_seconds;
    CommandResult cr;
    Status rs = run_walled_command(jobs_, clock_, spec.caller.principal, "play-" + spec.run_id,
                                   spec.caller.session_id, argv, spec.playbook_repo_dir, wall, env, deadline,
                                   redactor_, cr);
    out.job_id = cr.job_id;
    out.exit_code = cr.exit_code;
    out.log_tail = cr.output;
    if (!rs.ok()) {
        out.state = "failed";
        out.reason = rs.what;
        if (PlayRunResult* slot = find_run(spec.run_id)) *slot = out;
        (void)store_->upsert(out);
        return rs;
    }

    if (cr.timed_out) {
        out.state = "cancelled";
        out.reason = "plays: timed out";
    } else if (cr.signaled) {
        out.state = "cancelled";
        out.reason = "plays: signaled";
    } else if (cr.exit_code == 0) {
        out.state = "completed";
        out.reason = "ok";
    } else {
        out.state = "failed";
        out.reason = "plays: non-zero exit";
    }

    if (PlayRunResult* slot = find_run(spec.run_id)) *slot = out;
    Status ss = store_->upsert(out);
    if (!ss.ok()) return ss;
    (void)audit_.record(AuditKind::job_exit, spec.caller.principal, "edge:plays:" + spec.run_id, out.state,
                  "head=" + head40);
    return Status{};
}

Status PlaysRunner::cancel(const CallerIdentity& caller, const std::string& run_id, PlayRunResult& out) {
    PlayRunResult* r = find_run(run_id);
    if (r == nullptr) return Status{Code::not_found, 0, "plays cancel: unknown run_id"};
    if (!caller_authorized_for_run(caller, *r)) {
        (void)audit_.record(AuditKind::capability_refused, caller.principal, "plays:cancel:" + run_id,
                      "refused", "caller not authorized for run");
        return Status{Code::invalid, 0,
                      "plays cancel: caller '" + caller.principal + "' is not authorized to cancel run '" +
                          run_id + "'"};
    }
    if (r->state != "running" && r->state != "completed") {
        (void)audit_.record(AuditKind::capability_refused, caller.principal, "plays:cancel:" + run_id,
                      "refused", "play in non-cancellable state: " + r->state);
        return Status{Code::invalid, 0,
                      "plays cancel: run '" + run_id + "' is in state '" + r->state + "' and cannot be cancelled"};
    }
    if (r->job_id > 0) {
        JobRecord jr;
        Status gs = jobs_.get(r->job_id, jr);
        if (gs.ok() && jr.state == JobState::running) {
            Status cs = jobs_.cancel(r->job_id, jr);
            if (!cs.ok()) return cs;
        }
    }
    r->state = "cancelled";
    r->reason = "cancelled";
    out = *r;
    return store_->upsert(*r);
}

Status PlaysRunner::inspect(const std::string& run_id, PlayRunResult& out) const {
    const PlayRunResult* r = find_run(run_id);
    if (r == nullptr) return Status{Code::not_found, 0, "plays inspect: unknown run_id"};
    out = *r;
    return Status{};
}

}  // namespace nexus::app::edges
