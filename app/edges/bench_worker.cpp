#include "edges/edges.h"

#include <algorithm>
#include <filesystem>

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

bool has_ctrl_char(std::string_view s) noexcept {
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20u || c == 0x7Fu) return true;
    }
    return false;
}

std::string strip_trailing_slashes(std::string_view p) {
    while (p.size() > 1 && (p.back() == '/' || p.back() == '\\')) p.remove_suffix(1);
    return std::string(p);
}

bool has_dotdot_component(std::string_view p) noexcept {
    std::size_t i = 0;
    while (i <= p.size()) {
        std::size_t sep = p.find_first_of("/\\", i);
        if (sep == std::string_view::npos) sep = p.size();
        if (p.substr(i, sep - i) == "..") return true;
        if (sep == p.size()) break;
        i = sep + 1;
    }
    return false;
}

bool canonical_existing_dir(std::string_view raw, std::string& out) {
    out.clear();
    if (raw.empty() || has_dotdot_component(raw)) return false;
    const std::string trimmed = strip_trailing_slashes(raw);
    if (!is_absolute_executable_path(trimmed)) return false;

    std::error_code ec;
    const std::filesystem::path raw_path(trimmed);
    const std::filesystem::file_status lst = std::filesystem::symlink_status(raw_path, ec);
    if (ec || lst.type() == std::filesystem::file_type::symlink) return false;

    const std::filesystem::path canon = std::filesystem::canonical(raw_path, ec);
    if (ec || canon.empty()) return false;
    if (!std::filesystem::is_directory(canon, ec) || ec) return false;

    out = strip_trailing_slashes(canon.generic_string());
    return !out.empty();
}

bool path_under_root(std::string_view candidate_raw, std::string_view root_raw, std::string& out_canonical_candidate) {
    out_canonical_candidate.clear();
    std::string c;
    std::string r;
    if (!canonical_existing_dir(candidate_raw, c) || !canonical_existing_dir(root_raw, r)) {
        return false;
    }
    if (r == "/") return false;
    if (c == r ||
        (c.size() > r.size() && c.compare(0, r.size(), r) == 0 && c[r.size()] == '/')) {
        out_canonical_candidate = std::move(c);
        return true;
    }
    return false;
}

void append_unique(std::vector<std::string>& dst, const std::vector<std::string>& src) {
    for (const std::string& s : src) {
        if (std::find(dst.begin(), dst.end(), s) == dst.end()) dst.push_back(s);
    }
}

}  // namespace

BenchWorker::BenchWorker(GitEngine& git, JobManager& jobs, ReservePool& reserve, Clock& clock, AuditLog& audit,
                         BenchConfig cfg, const Redactor* redactor)
    : git_(git), jobs_(jobs), reserve_(reserve), clock_(clock), audit_(audit), cfg_(std::move(cfg)),
      redactor_(redactor != nullptr ? redactor : &owned_redactor_) {}

Status BenchWorker::run_deal(const WorkDealRequest& req, WorkDealResult& out) {
    out = WorkDealResult{};
    out.deal_id = req.deal_id;

    if (req.deal_id.empty() || !is_safe_rel_path(req.deal_id) ||
        !is_safe_git_ref(req.deal_id) ||
        req.deal_id.find('/') != std::string::npos || req.deal_id.find('\\') != std::string::npos ||
        has_ctrl_char(req.card_id) ||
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

    // 1. Channel MUST negotiate post-quantum TLS.
    std::string tls_why;
    if (!validate_pq_tls_handshake(req.channel_tls, cfg_.channel_tls_policy, tls_why)) {
        out.verdict = Verdict::refused;
        out.reason = tls_why;
        (void)audit_.record(AuditKind::capability_refused, req.caller.principal, "bench:pq-tls:" + req.deal_id,
                      "refused", tls_why);
        return Status{Code::invalid, 0, tls_why};
    }

    // 2. Domain & mirror authorization MUST succeed before claiming slots or cloning.
    DomainDecision dom;
    Status ds = git_.authorize_domain(req.caller, req.repo, req.mirror_path, dom);
    if (!ds.ok()) {
        out.verdict = Verdict::refused;
        out.reason = ds.what;
        return ds;
    }

    // security.md H11: bind source_repo_dir to the authorized target domain (fail closed by default).
    std::string source_repo_dir = req.source_repo_dir;
    if (cfg_.require_repo_root_binding || !cfg_.allowed_repo_roots.empty()) {
        std::string canonical_repo;
        const auto it = cfg_.allowed_repo_roots.find(dom.repo_domain);
        if (it != cfg_.allowed_repo_roots.end()) {
            for (const std::string& root : it->second) {
                if (path_under_root(req.source_repo_dir, root, canonical_repo)) {
                    break;
                }
                canonical_repo.clear();
            }
        }
        if (canonical_repo.empty()) {
            out.verdict = Verdict::refused;
            out.reason = "bench: source_repo_dir is outside allowed roots for target domain";
            (void)audit_.record(AuditKind::capability_refused, req.caller.principal, "bench:repo-root:" + req.deal_id,
                          "refused", req.source_repo_dir);
            return Status{Code::invalid, 0, out.reason};
        }
        source_repo_dir = std::move(canonical_repo);
    }

    // 3. Enforce non-admin wall profile.
    if (cfg_.worker_wall.admin_unwalled || cfg_.worker_wall.profile_id.empty()) {
        out.verdict = Verdict::refused;
        out.reason = "bench: worker requires non-admin WallSpec.profile_id";
        (void)audit_.record(AuditKind::capability_refused, req.caller.principal, "bench:wall:" + req.deal_id,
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
    acq.owner = req.caller.principal;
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

    ReserveGuard lease_guard{reserve_, req.caller.principal, acq_rep.your_lease.token};

    // 5. Stage isolated per-deal worktree with domain-only read-only mirror mount.
    Status mk = core::platform::durable_make_directory(req.work_root);
    if (!mk.ok()) return mk;
    const std::string worktree = req.work_root + "/deal-" + req.deal_id;
    Status ws = git_.create_worktree(req.caller, source_repo_dir, worktree, req.branch, req.base_ref, req.mirror_path);
    if (!ws.ok()) {
        out.verdict = Verdict::refused;
        out.reason = ws.what;
        return ws;
    }

    // security.md H11: pin the immutable 40-hex base commit SHA BEFORE running the untrusted deal command
    // so moving a mutable branch ref (e.g. `git branch -f main HEAD`) cannot hide out-of-PATHS edits.
    std::string base_sha;
    Status base_hs = git_.head_sha(req.caller, worktree, base_sha);
    if (!base_hs.ok() || !is_hex40(base_sha)) {
        (void)git_.remove_worktree(req.caller, source_repo_dir, worktree);
        out.verdict = Verdict::refused;
        out.reason = "bench: could not resolve immutable 40-hex base_sha before spawn";
        return Status{Code::invalid, 0, out.reason};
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
    Status exec_s = run_walled_command(jobs_, clock_, req.caller.principal, "bench-" + req.deal_id,
                                       req.caller.session_id, req.command_argv, worktree, wall, env, deadline,
                                       redactor_, cr);
    out.exit_code = cr.exit_code;
    out.log_tail = cr.output;
    if (!exec_s.ok()) {
        (void)git_.remove_worktree(req.caller, source_repo_dir, worktree);
        out.verdict = Verdict::refused;
        out.reason = exec_s.what;
        return exec_s;
    }

    // 7. Capture exact 40-hex HEAD SHA and enforce PATHS confinement.
    std::string head40;
    Status hs = git_.head_sha(req.caller, worktree, head40);
    if (hs.ok()) out.head_sha = head40;

    std::vector<std::string> diff_list;
    std::vector<std::string> dirty_list;
    Status ds_diff = git_.diff_names(req.caller, worktree, base_sha, "HEAD", diff_list);
    Status ds_dirty = git_.dirty_files(req.caller, worktree, dirty_list);
    append_unique(out.touched_files, diff_list);
    append_unique(out.touched_files, dirty_list);

    for (const std::string& rel : out.touched_files) {
        if (!path_matches_allowed_patterns(rel, req.allowed_paths)) {
            out.violated_paths.push_back(rel);
        }
    }

    (void)git_.remove_worktree(req.caller, source_repo_dir, worktree);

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
        (void)audit_.record(AuditKind::capability_refused, req.caller.principal, "bench:paths:" + req.deal_id,
                      "refused", out.violated_paths[0]);
    } else {
        out.verdict = Verdict::pass;
        out.reason = "ok";
    }

    (void)audit_.record(AuditKind::job_exit, req.caller.principal, "edge:bench:" + req.deal_id,
                  verdict_name(out.verdict), "head=" + out.head_sha);
    return Status{};
}

}  // namespace nexus::app::edges
