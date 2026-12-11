#include "edges/edges.h"
#include "edges/audit_gate.h"

#include <algorithm>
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

}  // namespace

BenchWorker::BenchWorker(GitEngine& git, JobManager& jobs, ReservePool& reserve, Clock& clock, AuditLog& audit,
                         BenchConfig cfg, const Redactor* redactor)
    : git_(git), jobs_(jobs), reserve_(reserve), clock_(clock), audit_(audit), cfg_(std::move(cfg)),
      redactor_(redactor != nullptr ? redactor : &owned_redactor_) {}

// Removes the deal's worktree. Removing what the bench itself made is a stop, never held back by the audit log
// (audit_gate.h): when git cannot run it (its job's intent record refused), the directory is removed without git, and
// create_worktree prunes the stale registration on the next add at that path, so a retry of the deal works.
namespace {
Status remove_deal_worktree(GitEngine& git, const WorkDealRequest& req, const std::string& worktree) {
    const Status gs = git.remove_worktree(req.caller, req.source_repo_dir, worktree);
    if (gs.ok() || audit_gate::is_done_unrecorded(gs)) return Status{};
    std::error_code ec;
    std::filesystem::remove_all(worktree, ec);
    if (ec || std::filesystem::exists(worktree, ec)) {
        return Status{Code::os, ec.value(),
                      "bench " + req.deal_id + ": worktree not removed (" + gs.what + "): " + worktree};
    }
    // Removed without git: when the audit log is why, the caller is told (the removal stands).
    if (audit_gate::is_audit_failure(gs)) return audit_gate::done_unrecorded("bench " + req.deal_id + " cleanup", gs);
    return Status{};
}
}  // namespace

Status BenchWorker::run_deal(const WorkDealRequest& req, WorkDealResult& out) {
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

    // 1. Channel MUST negotiate post-quantum TLS.
    std::string tls_why;
    if (!validate_pq_tls_handshake(req.channel_tls, cfg_.channel_tls_policy, tls_why)) {
        out.verdict = Verdict::refused;
        out.reason = tls_why;
        const Status au = audit_.record(AuditKind::capability_refused, req.caller.principal,
                                        "bench:pq-tls:" + req.deal_id, "refused", tls_why);
        const Status refusal = audit_gate::refused(Status{Code::invalid, 0, tls_why}, au);
        out.reason = refusal.what;
        return refusal;
    }

    // 2. Domain & mirror authorization MUST succeed before claiming slots or cloning.
    DomainDecision dom;
    Status ds = git_.authorize_domain(req.caller, req.repo, req.mirror_path, dom);
    if (!ds.ok()) {
        out.verdict = Verdict::refused;
        out.reason = ds.what;
        return ds;
    }

    // 3. Enforce non-admin wall profile.
    if (cfg_.worker_wall.admin_unwalled || cfg_.worker_wall.profile_id.empty()) {
        out.verdict = Verdict::refused;
        out.reason = "bench: worker requires non-admin WallSpec.profile_id";
        const Status au = audit_.record(AuditKind::capability_refused, req.caller.principal,
                                        "bench:wall:" + req.deal_id, "refused", out.reason);
        const Status refusal = audit_gate::refused(Status{Code::invalid, 0, out.reason}, au);
        out.reason = refusal.what;
        return refusal;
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

    // The deal's command is not undone once it has run, so its record is written before anything is staged for it,
    // and a record that cannot be written stops it with nothing made: only the slot, released by the guard
    // (audit_gate.h).
    const std::string subject = "edge:bench:" + req.deal_id;
    const Status intent = audit_.record(AuditKind::job_exit, req.caller.principal, subject, "intent",
                                        "card=" + req.card_id + ",branch=" + req.branch);
    if (!intent.ok()) {
        const Status refusal = audit_gate::not_done("bench " + req.deal_id, intent);
        out.verdict = Verdict::refused;
        out.reason = refusal.what;
        return refusal;
    }

    // 5. Stage isolated per-deal worktree with domain-only read-only mirror mount.
    Status mk = core::platform::durable_make_directory(req.work_root);
    if (!mk.ok()) return mk;
    const std::string worktree = req.work_root + "/deal-" + req.deal_id;
    Status ws = git_.create_worktree(req.caller, req.source_repo_dir, worktree, req.branch, req.base_ref, req.mirror_path);
    const Status staged_unrecorded = audit_gate::is_done_unrecorded(ws) ? ws : Status{};
    if (!ws.ok() && staged_unrecorded.ok()) {
        const Status au = audit_.record(AuditKind::job_exit, req.caller.principal, subject, "refused", "worktree");
        const Status refusal = audit_gate::refused(ws, au);
        out.verdict = Verdict::refused;
        out.reason = refusal.what;
        return refusal;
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
    // A command that ran and whose job record was not written is judged by its exit as it is (audit_gate.h).
    const bool ran = (exec_s.ok() || audit_gate::is_done_unrecorded(exec_s)) && cr.job_id != 0;
    if (!ran) {
        (void)remove_deal_worktree(git_, req, worktree);
        out.verdict = Verdict::refused;
        out.reason = exec_s.what;
        return exec_s;
    }

    // 7. Capture exact 40-hex HEAD SHA and enforce PATHS confinement.
    std::string head40;
    Status hs = git_.head_sha(req.caller, worktree, head40);
    const auto ran_ok = [](const Status& r) { return r.ok() || audit_gate::is_done_unrecorded(r); };
    if (ran_ok(hs)) out.head_sha = head40;

    std::vector<std::string> diff_list;
    std::vector<std::string> dirty_list;
    Status ds_diff = git_.diff_names(req.caller, worktree, req.base_ref, "HEAD", diff_list);
    Status ds_dirty = git_.dirty_files(req.caller, worktree, dirty_list);
    append_unique(out.touched_files, diff_list);
    append_unique(out.touched_files, dirty_list);

    Status paths_audit;
    for (const std::string& rel : out.touched_files) {
        if (!path_matches_allowed_patterns(rel, req.allowed_paths)) {
            out.violated_paths.push_back(rel);
        }
    }

    const Status cleanup = remove_deal_worktree(git_, req, worktree);

    // A read above that ran with its job record unwritten answered as it is; a read the audit log refused to run
    // leaves the verdict unknown, never FAIL on a read that did not run (audit_gate.h).
    Status read_refused;
    Status read_unrecorded;
    for (const Status* r : {&hs, &ds_diff, &ds_dirty}) {
        if (audit_gate::is_done_unrecorded(*r)) {
            read_unrecorded = audit_gate::first_failure(read_unrecorded, *r);
        } else if (audit_gate::is_audit_failure(*r)) {
            read_refused = audit_gate::first_failure(read_refused, *r);
        }
    }
    if (!read_refused.ok() && !cr.timed_out && !cr.signaled && cr.exit_code == 0) {
        out.verdict = Verdict::refused;
        out.reason = "bench: verdict unknown, a read after the command was not run: " + read_refused.what;
    } else if (cr.timed_out) {
        out.verdict = Verdict::fail;
        out.reason = "bench: job timed out past deadline";
    } else if (cr.signaled || cr.exit_code != 0) {
        out.verdict = Verdict::fail;
        out.reason = "bench: command exited non-zero";
    } else if (!ran_ok(hs) || !ran_ok(ds_diff) || !ran_ok(ds_dirty) || !is_hex40(out.head_sha)) {
        out.verdict = Verdict::fail;
        out.reason = "bench: missing or invalid 40-hex Head SHA";
    } else if (!out.violated_paths.empty()) {
        out.verdict = Verdict::fail;
        out.reason = "bench: PATHS escape detected (" + out.violated_paths[0] + ")";
        const Status au = audit_.record(AuditKind::capability_refused, req.caller.principal,
                                        "bench:paths:" + req.deal_id, "refused", out.violated_paths[0]);
        if (!au.ok()) paths_audit = au;
        out.reason = audit_gate::refused(Status{Code::invalid, 0, out.reason}, au).what;
    } else {
        out.verdict = Verdict::pass;
        out.reason = "ok";
    }

    // The command has run: an outcome record (or the PATHS refusal's) that is not written is the caller's error, with
    // the verdict still in out; the intent record stands for the run.
    const Status au = audit_.record(AuditKind::job_exit, req.caller.principal, subject, verdict_name(out.verdict),
                                    "head=" + out.head_sha);
    if (!au.ok()) return audit_gate::done_unrecorded("bench " + req.deal_id, au);
    if (!paths_audit.ok()) return audit_gate::done_unrecorded("bench " + req.deal_id, paths_audit);
    if (!exec_s.ok()) return exec_s;
    for (const Status& note : {read_refused, read_unrecorded, staged_unrecorded, cleanup}) {
        if (!note.ok()) return note;
    }
    return Status{};
}

}  // namespace nexus::app::edges
