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

std::string fingerprint_spec(const PlaySpec& spec) {
    std::ostringstream oss;
    oss << spec.playbook_repo_dir << "|" << spec.playbook_path << "|" << (spec.check_mode ? "1" : "0") << "|";
    for (const FleetHostRecord& h : spec.hosts) {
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

std::string build_inventory_json(const std::vector<FleetHostRecord>& hosts, const std::vector<std::string>& ssh_opts) {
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

// path is root itself or below it, with no ".." component anywhere (so it cannot climb back out of root).
bool key_path_under(const std::string& path, const std::string& root) {
    if (!is_absolute_executable_path(path) || !is_absolute_executable_path(root)) return false;
    if ((path + "/").find("/../") != std::string::npos || (root + "/").find("/../") != std::string::npos) return false;
    std::string base = root;
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    return path.size() > base.size() && path.compare(0, base.size(), base) == 0 && path[base.size()] == '/';
}

std::string build_vars_json(const std::vector<std::pair<std::string, std::string>>& vars) {
    std::ostringstream oss;
    oss << "{";
    for (std::size_t i = 0; i < vars.size(); ++i) {
        if (i > 0) oss << ",";
        oss << json_esc(vars[i].first) << ":" << json_esc(vars[i].second);
    }
    oss << "}\n";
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

Status PlaysRunner::load() { return store_->load_all(runs_); }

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
    for (const FleetHostRecord& h : spec.hosts) {
        if (h.domain == AccessDomain::mas && spec.caller.owner != AiOwner::glenn) {
            (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:host:" + h.name,
                          "refused", "non-glenn owner denied mas host");
            return Status{Code::invalid, 0, "plays: robot/patrick caller denied mas host '" + h.name + "'"};
        }
    }
    for (const FleetHostRecord& h : spec.hosts) {
        if (h.identity_key_path.empty()) continue;
        bool under_own_root = false;
        for (const auto& kr : cfg_.key_roots) {
            if (kr.first == h.domain && key_path_under(h.identity_key_path, kr.second)) under_own_root = true;
        }
        if (!under_own_root) {
            (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:key:" + h.name,
                                "refused", "identity key outside the " + std::string(access_domain_name(h.domain)) +
                                               " key root");
            return Status{Code::invalid, 0, "plays: host '" + h.name + "' identity_key_path is not under the " +
                                                std::string(access_domain_name(h.domain)) + " key root"};
        }
    }
    for (const auto& kv : spec.extra_vars) {
        if (Redactor::contains_secret_shape(kv.second)) {
            (void)audit_.record(AuditKind::capability_refused, spec.caller.principal, "plays:extra_vars:" + kv.first,
                          "refused", "raw secret forbidden");
            return Status{Code::invalid, 0, "plays: raw secret values forbidden in extra_vars"};
        }
    }

    const std::string fp = fingerprint_spec(spec);
    if (const PlayRunResult* prev = find_run(spec.run_id)) {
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
    const std::string vars_path = spec.scratch_dir + "/vars-" + spec.run_id + ".json";
    const std::string inv_json = build_inventory_json(spec.hosts, ssh_opts);
    const std::string vars_json = build_vars_json(spec.extra_vars);

    Status ws = core::platform::durable_replace(inv_path, inv_json.data(), inv_json.size(), false);
    if (!ws.ok()) return ws;
    ws = core::platform::durable_replace(vars_path, vars_json.data(), vars_json.size(), false);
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
    };

    out.run_id = spec.run_id;
    out.spec_fingerprint = fp;
    out.check_mode = spec.check_mode;
    out.playbook_head_sha = head40;
    out.inventory_path = inv_path;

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
        runs_.push_back(out);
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

    runs_.push_back(out);
    Status ss = store_->upsert(out);
    if (!ss.ok()) return ss;
    (void)audit_.record(AuditKind::job_exit, spec.caller.principal, "edge:plays:" + spec.run_id, out.state,
                  "head=" + head40);
    return Status{};
}

Status PlaysRunner::cancel(const std::string& run_id, PlayRunResult& out) {
    PlayRunResult* r = find_run(run_id);
    if (r == nullptr) return Status{Code::not_found, 0, "plays cancel: unknown run_id"};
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
