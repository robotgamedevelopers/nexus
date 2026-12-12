#include "edges/edges.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <system_error>

namespace nexus::app::edges {

const char* verdict_name(Verdict v) {
    switch (v) {
        case Verdict::pass: return "PASS";
        case Verdict::fail: return "FAIL";
        case Verdict::busy: return "BUSY";
        case Verdict::refused: return "REFUSED";
    }
    return "REFUSED";
}

namespace {

struct ReserveGuard {
    ReservePool& pool;
    std::string owner;
    std::string lease;
    ~ReserveGuard() {
        if (!lease.empty()) {
            ReserveRequest rel;
            rel.action = "release";
            rel.owner = owner;
            rel.lease = lease;
            rel.job = true;
            ReserveReply ignored;
            (void)pool.execute(rel, ignored);
        }
    }
};

void append_unique(std::vector<std::string>& dst, const std::vector<std::string>& src) {
    for (const std::string& s : src) {
        if (std::find(dst.begin(), dst.end(), s) == dst.end()) dst.push_back(s);
    }
}

bool same_caller(const CallerIdentity& a, const CallerIdentity& b) {
    return a.principal == b.principal && a.ssh_key_prefix == b.ssh_key_prefix && a.owner == b.owner &&
           a.session_id == b.session_id && a.workspace_org == b.workspace_org;
}

bool no_caller_claim(const CallerIdentity& c) {
    return same_caller(c, CallerIdentity{});
}

bool lower_case_equal(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto x = static_cast<unsigned char>(a[i]);
        const auto y = static_cast<unsigned char>(b[i]);
        if (std::tolower(x) != std::tolower(y)) return false;
    }
    return true;
}

bool has_dot_component(const std::string& p) {
    std::size_t i = 0;
    while (i <= p.size()) {
        std::size_t slash = p.find('/', i);
        if (slash == std::string::npos) slash = p.size();
        const std::string part = p.substr(i, slash - i);
        if (part == "." || part == "..") return true;
        if (slash == p.size()) break;
        i = slash + 1;
    }
    return false;
}

// Whether path lies at or under root once every symlink in the part of either that exists is resolved, so a link
// inside the root that leads out of it does not count as inside. A "." or ".." segment is refused outright.
bool within_root(const std::string& path, const std::string& root) {
    namespace fs = std::filesystem;
    if (!is_absolute_executable_path(path) || !is_absolute_executable_path(root) || has_dot_component(path) ||
        has_dot_component(root)) {
        return false;
    }
    std::error_code pe;
    std::error_code re;
    const fs::path p = fs::weakly_canonical(fs::path(path), pe);
    const fs::path r = fs::weakly_canonical(fs::path(root), re);
    if (pe || re || p.empty() || r.empty()) return false;
    auto pi = p.begin();
    for (const fs::path& part : r) {
        if (part.empty()) continue;  // a trailing separator
        while (pi != p.end() && pi->empty()) ++pi;
        if (pi == p.end() || *pi != part) return false;
        ++pi;
    }
    return true;
}

bool within_caller_roots(const std::vector<BenchRoot>& roots, const std::string& principal, const std::string& path) {
    for (const BenchRoot& r : roots) {
        if (!r.principal.empty() && r.principal == principal && within_root(path, r.root)) return true;
    }
    return false;
}

}  // namespace

BenchWorker::BenchWorker(GitEngine& git, JobManager& jobs, ReservePool& reserve, Clock& clock, AuditLog& audit,
                         BenchConfig cfg, const Redactor* redactor)
    : git_(git), jobs_(jobs), reserve_(reserve), clock_(clock), audit_(audit), cfg_(std::move(cfg)),
      redactor_(redactor != nullptr ? redactor : &owned_redactor_) {}

Status BenchWorker::run_deal(const BenchChannel& channel, const WorkDealRequest& req, WorkDealResult& out) {
    out = WorkDealResult{};
    out.deal_id = req.deal_id;

    if (req.deal_id.empty() || !is_safe_rel_path(req.deal_id) ||
        !is_absolute_executable_path(req.source_repo_dir) ||
        !is_absolute_executable_path(req.work_root) ||
        req.command_argv.empty() || !is_absolute_executable_path(req.command_argv[0]) ||
        !is_safe_git_ref(req.base_ref) || !is_safe_git_ref(req.branch) || req.required_slots < 1) {
        out.verdict = Verdict::refused;
        out.reason = "bench: invalid work deal arguments";
        return Status{Code::invalid, 0, out.reason};
    }

    // PATHS confinement fails closed: a deal must name what it may touch, so an empty list is refused, as the
    // sprint layer and add_card refuse it. A pattern the matcher cannot honour (empty, rooted, unsafe, or
    // with a "//" or "/./" inside) is refused too, rather than run the card and fail every file it touched.
    // Both refusals come before any TLS, slot, clone or spawn.
    if (req.allowed_paths.empty()) {
        out.verdict = Verdict::refused;
        out.reason = "bench: empty PATHS (a deal must name what it may touch)";
        return Status{Code::invalid, 0, out.reason};
    }
    for (const std::string& pat : req.allowed_paths) {
        if (!is_usable_allowed_pattern(pat)) {
            out.verdict = Verdict::refused;
            out.reason = "bench: unusable PATHS pattern (empty, rooted, unsafe, or with // or /./ inside)";
            return Status{Code::invalid, 0, out.reason};
        }
    }

    // 0. Identity is bound at the transport (audit r2, identity A): the caller is the channel's, never the deal's.
    //    A deal may restate it; a deal naming anyone else is refused.
    const CallerIdentity& caller = channel.caller;
    if (caller.principal.empty()) {
        out.verdict = Verdict::refused;
        out.reason = "bench: the channel carries no bound caller";
        return Status{Code::invalid, 0, out.reason};
    }
    if (!no_caller_claim(req.caller) && !same_caller(req.caller, caller)) {
        out.verdict = Verdict::refused;
        out.reason = "bench: the deal's caller is not the channel's bound caller";
        (void)audit_.record(AuditKind::capability_refused, caller.principal, "bench:caller:" + req.deal_id,
                            "refused", "deal claims " + req.caller.principal);
        return Status{Code::invalid, 0, out.reason};
    }

    // 1. Channel MUST negotiate post-quantum TLS: judged on the handshake the transport completed, not on a
    //    struct the requester filled in.
    std::string tls_why;
    if (!validate_pq_tls_handshake(channel.tls, cfg_.channel_tls_policy, tls_why)) {
        out.verdict = Verdict::refused;
        out.reason = tls_why;
        (void)audit_.record(AuditKind::capability_refused, caller.principal, "bench:pq-tls:" + req.deal_id,
                      "refused", tls_why);
        return Status{Code::invalid, 0, tls_why};
    }

    // 1b. No confused deputy: the worker reads and writes only in roots the bound seat owns, and the source repo
    //     is the one the deal names (a local repo granted as that repo), so the domain checked below is the
    //     domain of the bytes actually used.
    if (!within_caller_roots(cfg_.caller_roots, caller.principal, req.source_repo_dir) ||
        !within_caller_roots(cfg_.caller_roots, caller.principal, req.work_root)) {
        out.verdict = Verdict::refused;
        out.reason = "bench: source_repo_dir and work_root must lie in the caller's own roots";
        (void)audit_.record(AuditKind::capability_refused, caller.principal, "bench:roots:" + req.deal_id,
                            "refused", out.reason);
        return Status{Code::invalid, 0, out.reason};
    }
    RepoRef src_repo;
    if (!git_.parse_repo(req.source_repo_dir, src_repo).ok() || !lower_case_equal(src_repo.org, req.repo.org) ||
        !lower_case_equal(src_repo.name, req.repo.name)) {
        out.verdict = Verdict::refused;
        out.reason = "bench: source_repo_dir is not a local repo granted as " + req.repo.org + "/" + req.repo.name;
        (void)audit_.record(AuditKind::capability_refused, caller.principal, "bench:repo:" + req.deal_id,
                            "refused", out.reason);
        return Status{Code::invalid, 0, out.reason};
    }

    // 2. Domain & mirror authorization MUST succeed before claiming slots or cloning.
    DomainDecision dom;
    Status ds = git_.authorize_domain(caller, req.repo, req.mirror_path, dom);
    if (!ds.ok()) {
        out.verdict = Verdict::refused;
        out.reason = ds.what;
        return ds;
    }

    // 3. Enforce non-admin wall profile.
    if (cfg_.worker_wall.admin_unwalled || cfg_.worker_wall.profile_id.empty()) {
        out.verdict = Verdict::refused;
        out.reason = "bench: worker requires non-admin WallSpec.profile_id";
        (void)audit_.record(AuditKind::capability_refused, caller.principal, "bench:wall:" + req.deal_id,
                      "refused", out.reason);
        return Status{Code::invalid, 0, out.reason};
    }

    // 4. Acquire A6 ReservePool slots before spawning any work.
    const std::int64_t deadline = req.deadline_seconds > 0 ? req.deadline_seconds : cfg_.default_deadline_seconds;
    int minutes = static_cast<int>((deadline + 59) / 60);
    if (minutes < jobs::kMinReserveMinutes) minutes = jobs::kMinReserveMinutes;
    if (minutes > jobs::kMaxReserveMinutes) minutes = jobs::kMaxReserveMinutes;

    ReserveRequest acq;
    acq.action = "acquire";
    acq.owner = caller.principal;
    acq.has_minutes = true;
    acq.minutes = minutes;
    acq.job = true;
    if (req.exclusive) {
        acq.has_exclusive = true;
        acq.exclusive = true;
    } else {
        acq.has_slots = true;
        acq.slots = req.required_slots;
    }

    ReserveReply acq_rep;
    Status rs = reserve_.execute(acq, acq_rep);
    if (!rs.ok()) {
        out.verdict = Verdict::refused;
        out.reason = rs.what;
        return rs;
    }
    if (acq_rep.state != "held") {
        out.verdict = Verdict::busy;
        out.reserve_exit_hint = acq_rep.exit_code_hint;
        out.reason = "bench: reserve pool busy";
        return Status{Code::busy, acq_rep.exit_code_hint, out.reason};
    }

    ReserveGuard lease_guard{reserve_, caller.principal, acq_rep.your_lease.token};

    // 5. Stage isolated per-deal worktree with domain-only read-only mirror mount.
    Status mk = core::platform::durable_make_directory(req.work_root);
    if (!mk.ok()) return mk;
    const std::string worktree = req.work_root + "/deal-" + req.deal_id;
    Status ws = git_.create_worktree(caller, req.source_repo_dir, worktree, req.branch, req.base_ref, req.mirror_path);
    if (!ws.ok()) {
        out.verdict = Verdict::refused;
        out.reason = ws.what;
        return ws;
    }

    // 6. Execute deal command inside A5/A6 wall (zero ambient env/SSH keys, zero ungranted network).
    WallSpec wall = cfg_.worker_wall;
    wall.admin_unwalled = false;
    wall.allow_network = false;
    wall.rw_paths.push_back(worktree);
    if (!req.mirror_path.empty()) wall.ro_paths.push_back(req.mirror_path);

    const std::vector<std::string> env = {
        "HOME=" + worktree,
        "PATH=/usr/bin:/bin",
        "NEXUS_DEAL_ID=" + req.deal_id,
        "NEXUS_CARD_ID=" + req.card_id,
    };

    CommandResult cr;
    Status exec_s = run_walled_command(jobs_, clock_, caller.principal, "bench-" + req.deal_id,
                                       caller.session_id, req.command_argv, worktree, wall, env, deadline,
                                       redactor_, cr);
    out.exit_code = cr.exit_code;
    out.log_tail = cr.output;
    if (!exec_s.ok()) {
        (void)git_.remove_worktree(caller, req.source_repo_dir, worktree);
        out.verdict = Verdict::refused;
        out.reason = exec_s.what;
        return exec_s;
    }

    // 7. Capture exact 40-hex HEAD SHA and enforce PATHS confinement.
    std::string head40;
    Status hs = git_.head_sha(caller, worktree, head40);
    if (hs.ok()) out.head_sha = head40;

    std::vector<std::string> diff_list;
    std::vector<std::string> dirty_list;
    Status ds_diff = git_.diff_names(caller, worktree, req.base_ref, "HEAD", diff_list);
    Status ds_dirty = git_.dirty_files(caller, worktree, dirty_list);
    append_unique(out.touched_files, diff_list);
    append_unique(out.touched_files, dirty_list);

    for (const std::string& rel : out.touched_files) {
        if (!path_matches_allowed_patterns(rel, req.allowed_paths)) {
            out.violated_paths.push_back(rel);
        }
    }

    (void)git_.remove_worktree(caller, req.source_repo_dir, worktree);

    if (cr.timed_out) {
        out.verdict = Verdict::fail;
        out.reason = "bench: job timed out past deadline";
    } else if (cr.signaled || cr.exit_code != 0) {
        out.verdict = Verdict::fail;
        out.reason = "bench: command exited non-zero";
    } else if (!hs.ok() || !ds_diff.ok() || !ds_dirty.ok() || !is_hex40(out.head_sha)) {
        out.verdict = Verdict::fail;
        out.reason = "bench: missing or invalid 40-hex Head SHA";
    } else if (!out.violated_paths.empty()) {
        out.verdict = Verdict::fail;
        out.reason = "bench: PATHS escape detected (" + out.violated_paths[0] + ")";
        (void)audit_.record(AuditKind::capability_refused, caller.principal, "bench:paths:" + req.deal_id,
                      "refused", out.violated_paths[0]);
    } else {
        out.verdict = Verdict::pass;
        out.reason = "ok";
    }

    (void)audit_.record(AuditKind::job_exit, caller.principal, "edge:bench:" + req.deal_id,
                  verdict_name(out.verdict), "head=" + out.head_sha);
    return Status{};
}

}  // namespace nexus::app::edges
