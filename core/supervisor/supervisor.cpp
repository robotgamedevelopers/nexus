// nexus core, layer 7: paired (app server, app window) swap state machine and survival recovery.
#include "supervisor/supervisor.h"

#include "interface/interface.h"

namespace nexus::core::supervisor {

namespace {

bool elapsed_at_least(std::int64_t now, std::int64_t since, std::int64_t threshold) { if (threshold <= 0) return true;
    return now >= since && (static_cast<std::uint64_t>(now) - static_cast<std::uint64_t>(since)) >= static_cast<std::uint64_t>(threshold); }
Status refuse(Code code, const std::string& what) { return {code, 0, what}; }
std::string format_exit(const platform::ExitStatus& st) { return (st.signaled ? "signal " : "exit code ") + std::to_string(st.code); }
// An exit, with what the peer saw when it saw it (a closed connection, a refused frame), when it said.
std::string format_exit(const AppEvent& ev) {
    return format_exit(ev.exit_status) + (ev.detail.empty() ? "" : ": " + ev.detail);
}
const char* role_name(AppRole role) { return role == AppRole::server ? "server" : "window"; } void erase_str(std::vector<std::string>& v, const std::string& id) {
    for (auto it = v.begin(); it != v.end();) it = (*it == id) ? v.erase(it) : std::next(it); }

}  // namespace

Supervisor::Supervisor(std::string root, RecordStore& store, HeldHost& held, AppPeer& peer, boot::Clock& clock, Options options, PackageVerifier& verifier, Observer* observer)
    : root_(std::move(root)), store_(store), held_(held), peer_(peer), clock_(clock), options_(options), verifier_(verifier), observer_(observer) {}
void Supervisor::stop_and_revoke(PairId& pair) {
    if (pair == 0) return;
    const std::int64_t before = monotonic_now_ms();
    (void)peer_.stop_pair(pair); held_.revoke(pair); pair = 0;
    // It may have waited for a login to be saved. Nobody was heard meanwhile: that is no silence of the other pair's.
    const std::int64_t took = monotonic_now_ms() - before;
    for (std::int64_t* beat : {&lg_srv_hb_ms_, &lg_win_hb_ms_, &cand_srv_hb_ms_, &cand_win_hb_ms_}) *beat += took;
}
void Supervisor::clear_cand_state() { cand_id_.clear(); cand_handover_.clear(); cand_pending_surface_ = 0; cand_has_new_surface_ = false; promote_retry_at_ms_ = 0; }

std::int64_t Supervisor::monotonic_now_ms() { const std::int64_t raw = clock_.now_ms();
    if (!has_clock_ms_ || raw > last_clock_ms_) { last_clock_ms_ = raw; has_clock_ms_ = true; }
    return last_clock_ms_; }

std::string Supervisor::app_dir(const std::string& build_id) const { return root_ + "/apps/" + build_id; }
bool Supervisor::placed_on_disk(const std::string& build_id) const { return store_.build_placed(root_, build_id); }
Status Supervisor::read_manifest(const std::string& build_id, ManifestInfo& out) const { return store_.read_build_manifest_info(root_, build_id, out); }
Status Supervisor::verify_placed(const std::string& build_id) const { return store_.verify_build_placed(root_, build_id, verifier_); }

bool Supervisor::is_shunned(const std::string& build_id, std::string* reason) const {
    for (const ShunEntry& e : record_.shun) if (e.id == build_id) { if (reason) *reason = e.reason; return true; }
    return false; }

void Supervisor::sync_external_shuns() { SupervisorRecord disk;
    if (!store_.load(disk).ok()) return;
    for (const ShunEntry& dsh : disk.shun) { if (dsh.id.empty() || dsh.id == record_.last_good) continue;
        bool has = false;
        for (const ShunEntry& cur : record_.shun) if (cur.id == dsh.id) { has = true; break; }
        if (!has) { erase_str(record_.good_ring, dsh.id); record_.shun.push_back(dsh); } }
    record_.held_ids = std::move(disk.held_ids);
    record_.held_processes = std::move(disk.held_processes);
}

void Supervisor::add_shun(const std::string& build_id, const std::string& reason, std::int64_t now) { if (build_id.empty() || build_id == record_.last_good) return;
    erase_str(record_.good_ring, build_id);
    for (ShunEntry& e : record_.shun) if (e.id == build_id) { e.reason = reason; e.at_ms = now; return; }
    record_.shun.push_back({build_id, reason, now}); } void Supervisor::push_good_ring(const std::string& build_id) { if (build_id.empty()) return;
    erase_str(record_.good_ring, build_id);
    record_.good_ring.insert(record_.good_ring.begin(), build_id);
    if (record_.good_ring.size() > kMaxGoodRing) record_.good_ring.resize(kMaxGoodRing);
    record_.last_good = build_id; }

Status Supervisor::save_record_durable() { platform::EmergencyFdReserve::ScopedLoan loan(fd_reserve_, 4);
    Status s = store_.save(record_);
    if (platform::is_no_space(s)) { bool rel = false;
        if (record::release_ballast(root_, &rel).ok() && rel) s = store_.save(record_); }
    if (s.ok()) sync_external_shuns();
    return s; }

void Supervisor::emit(Step s, const std::string& id, bool flag, const std::string& detail) { if (observer_) observer_->on_step(s, id, flag, detail); }

void Supervisor::record_lg_crash(std::int64_t now) { std::vector<std::int64_t> kept;
    for (std::int64_t ts : lg_crash_times_) if (!elapsed_at_least(now, ts, options_.crash_loop_window_ms)) kept.push_back(ts);
    kept.push_back(now); lg_crash_times_ = std::move(kept); }
bool Supervisor::crash_loop_reached(std::int64_t) { return static_cast<int>(lg_crash_times_.size()) >= options_.crash_loop_limit; }

void Supervisor::transition_rescue(const std::string& build_id, const std::string& reason, bool persist_record) { stop_and_revoke(cand_pair_); stop_and_revoke(lg_pair_);
    active_pair_ = 0; lg_idle_ = false; clear_cand_state();
    rollback_window_handover_.clear();
    unsaved_server_handover_.clear();
    lg_pending_surface_ = 0; lg_has_new_surface_ = false; restart_ready_to_present_ = false; presented_surface_ = 0; peer_.switch_presentation(0, 0, ++record_.next_frame_seq);
    record_.probation.clear(); record_.rescue_build = build_id; record_.rescue_reason = reason; if (persist_record) (void)save_record_durable();
    pending_start_fail_.clear();
    phase_ = Phase::rescue; }

void Supervisor::advance_good_ring_or_rescue(const std::string& failing_id, const std::string& reason, std::int64_t now) { ManifestInfo failing_mf{};
    rollback_window_handover_.clear();
    unsaved_server_handover_.clear();
    const bool have_failing_mf = !failing_id.empty() && read_manifest(failing_id, failing_mf).ok();
    if (!failing_id.empty()) { erase_str(record_.good_ring, failing_id);
        if (record_.last_good == failing_id) record_.last_good.clear();
        add_shun(failing_id, "last_good crash-looped: " + reason, now); } while (!record_.good_ring.empty()) { const std::string fb = record_.good_ring.front();
        ManifestInfo fb_mf{};
        const bool ok = validate_candidate("last_good", fb, &fb_mf).ok() && (!have_failing_mf ||
            interface::check_state_epoch_compat(failing_mf.min_readable_state_epoch, failing_mf.current_state_epoch,
                                                fb_mf.min_readable_state_epoch, fb_mf.current_state_epoch).ok());
        if (ok) { record_.last_good = fb; lg_crash_times_.clear();
            Status ss = save_record_durable();
            if (!ss.ok()) { transition_rescue(fb, "failed to persist ring step-back: " + ss.what); return; }
            begin_restart_last_good("step back good_ring to " + fb, now);
            emit(Step::ring_step_back, fb, true, reason);
            return; } record_.good_ring.erase(record_.good_ring.begin()); } record_.last_good.clear();
    transition_rescue(failing_id, "last_good crash-looped (" + std::to_string(lg_crash_times_.size()) + " times): " + reason); }

Status Supervisor::validate_options() const { if (options_.core_version.major == 0) return refuse(Code::invalid, "supervisor: core_version major must be >= 1");
    if (options_.check_timeout_ms <= 0 || options_.probation_ms <= 0 || options_.heartbeat_timeout_ms <= 0)
        return refuse(Code::invalid, "supervisor: timeouts must be positive");
    if (options_.crash_loop_window_ms < 0 || options_.crash_loop_limit <= 0 || options_.refused_retry_ms <= 0 || options_.max_frame_wait_ms <= 0)
        return refuse(Code::invalid, "supervisor: crash loop / frame wait limits out of range");
    return Status{}; }

Status Supervisor::place(const AppPackage& pkg, std::string& out_id) { if (Status vs = validate_options(); !vs.ok()) return vs;
    Status s = place_package(root_, store_, verifier_, pkg, out_id);
    if (s.ok()) emit(Step::place, out_id);
    return s; }

Status Supervisor::start() { if (Status vs = validate_options(); !vs.ok()) return vs;
    stop_and_revoke(cand_pair_); stop_and_revoke(lg_pair_);
    active_pair_ = 0; lg_idle_ = false; clear_cand_state();
    rollback_window_handover_.clear();
    unsaved_server_handover_.clear();
    if (options_.emergency_fd_reserve > 0) (void)fd_reserve_.reserve(options_.emergency_fd_reserve);
    SupervisorRecord loaded;
    Status s = store_.load(loaded);
    if (!s.ok()) { record_ = SupervisorRecord{};
        transition_rescue("", "failed to load supervisor record: " + s.what, false);
        return Status{s.code, s.os_error, record_.rescue_reason}; } record_ = std::move(loaded);
    if (!record_.last_good.empty() && record_.good_ring.empty()) record_.good_ring.push_back(record_.last_good);
    presented_surface_ = lg_surface_ = lg_pending_surface_ = 0; lg_has_new_surface_ = restart_ready_to_present_ = false;
    pending_fail_id_.clear(); pending_fail_reason_.clear(); pending_start_fail_.clear(); lg_crash_times_.clear();

    has_clock_ms_ = false;
    const std::int64_t now = monotonic_now_ms();
    if (!record_.probation.empty()) {
        // A swap or probation cut short by a restart (a power loss, or a promotion whose save failed before the core
        // went down) is not the candidate's fault: it is cleared, not shunned, and the build can be swapped in again.
        // (It used to be shunned as "interrupted", a build that had just passed probation too.)
        record_.probation.clear();
        (void)save_record_durable();
    } if (record_.last_good.empty()) { transition_rescue("", "no last_good application build recorded"); return Status{}; }
    if (Status vs = validate_candidate("last_good", record_.last_good); !vs.ok()) { const std::string why = vs.what, first_bad = record_.last_good;
        if (!record_.good_ring.empty() && record_.good_ring.front() == first_bad) record_.good_ring.erase(record_.good_ring.begin());
        while (!record_.good_ring.empty()) { const std::string fb = record_.good_ring.front();
            if (validate_candidate("last_good", fb).ok()) { record_.last_good = fb; (void)save_record_durable();
                begin_restart_last_good("fallback in good_ring at startup", now);
                emit(Step::ring_step_back, fb, true, why);
                return Status{}; } record_.good_ring.erase(record_.good_ring.begin()); } transition_rescue(first_bad, why);
        return Status{}; } begin_restart_last_good("initial startup of last_good", now);
    return Status{}; }

void Supervisor::begin_restart_last_good(const std::string& reason, std::int64_t now) { (void)reason; const PairId pid = next_pair_id_++;
    Status s = peer_.start_pair_with_window_handover(pid, record_.last_good, app_dir(record_.last_good),
                                                     unsaved_server_handover_.empty() ? record_.handover : unsaved_server_handover_,
                                                     rollback_window_handover_,
                                                     options_.candidate_limits);
    if (!s.ok()) {
        // A start that fails is a failed restart, judged at the next step as one is (fail_restart_last_good): tried
        // again below the crash-loop limit, then the ring steps back. Never straight to rescue on the first failure.
        lg_pair_ = 0;
        active_pair_ = 0;
        restart_ready_to_present_ = false;
        check_ = CheckState{};
        check_.started_ms = now;
        pending_start_fail_ = "last_good failed to start: " + s.what;
        phase_ = Phase::restarting_last_good;
        return;
    }
    if (!(s = held_.lend_to(pid)).ok()) { PairId p = pid; stop_and_revoke(p);
        transition_rescue(record_.last_good, "failed to lend held processes to last_good: " + s.what);
        return; } lg_pair_ = pid; lg_idle_ = restart_ready_to_present_ = false;
    check_ = CheckState{}; check_.started_ms = lg_srv_hb_ms_ = lg_win_hb_ms_ = now;
    phase_ = Phase::restarting_last_good; }

Status Supervisor::validate_candidate(const char* op, const std::string& id, ManifestInfo* out_mf) const {
    const std::string prefix = std::string(op) + (std::string(op) == "last_good" ? "" : " " + id); std::string shun_why;
    if (is_shunned(id, &shun_why)) return refuse(Code::invalid, prefix + ": build is shunned (" + shun_why + ")");
    if (!placed_on_disk(id)) return refuse(Code::not_found, prefix + ": build is missing under apps/");
    ManifestInfo mf{};
    if (Status s = read_manifest(id, mf); !s.ok()) return s;
    if (!options_.core_version.accepts(mf.schema))
        return refuse(Code::invalid, prefix + ": incompatible Core.schema version: core " + options_.core_version.str() + ", app needs " + mf.schema.req_str());
    if (Status s = verify_placed(id); !s.ok()) return refuse(s.code, prefix + ": signature verification failed: " + s.what);
    if (out_mf != nullptr) *out_mf = mf;
    return Status{}; }

Status Supervisor::swap(const std::string& build_id) { if (Status vs = validate_options(); !vs.ok()) return vs;
    if (!valid_build_id(build_id)) return refuse(Code::invalid, "swap " + build_id + ": invalid build id");
    if (phase_ != Phase::running && phase_ != Phase::rescue && phase_ != Phase::refused) return refuse(Code::busy, "swap " + build_id + ": supervisor is not idle");
    sync_external_shuns();
    if (build_id == record_.last_good)
        return refuse(Code::exists, phase_ != Phase::running ? "swap " + build_id + ": is already last_good (use rollback_to to restart from rescue)"
                                                           : "swap " + build_id + ": already running as last_good");
    ManifestInfo mf{};
    Status s = validate_candidate("swap", build_id, &mf); if (!s.ok()) return s;
    if (!record_.last_good.empty()) { ManifestInfo lg_mf{};
        if (read_manifest(record_.last_good, lg_mf).ok()) {
            s = interface::check_state_epoch_compat(mf.min_readable_state_epoch, mf.current_state_epoch, lg_mf.min_readable_state_epoch, lg_mf.current_state_epoch);
            if (!s.ok()) return s; } }
    const std::int64_t now = monotonic_now_ms();
    const auto prev_ho = record_.handover;
    const auto prev_held = record_.held_ids;
    swap_from_running_ = lg_pair_ != 0;
    swap_from_refused_ = phase_ == Phase::refused;
    terminal_drain_ = false;
    // From refused, what the last server and window handed over is still nobody's: the candidate has it.
    if (!swap_from_refused_) rollback_window_handover_.clear();
    auto abort_swap = [&](const Status& failure) {
        if (terminal_drain_) begin_restart_last_good(failure.what, monotonic_now_ms());
        else if (!swap_from_refused_) rollback_window_handover_.clear();
        return failure;
    };
    if (swap_from_running_) {
        std::vector<std::uint8_t> server_handover;
        s = peer_.request_pair_handover(lg_pair_, server_handover, rollback_window_handover_);
        terminal_drain_ = peer_.terminal_handover(lg_pair_);
        if (terminal_drain_) {
            // A terminal drain is planned retirement, never a last-good crash.
            // Keep both transfers available for recovery before any fallible step.
            stop_and_revoke(lg_pair_);
            active_pair_ = 0;
            lg_pending_surface_ = 0;
            lg_has_new_surface_ = false;
            if (!s.ok()) unsaved_server_handover_ = std::move(server_handover);
        }
        if (!s.ok()) return abort_swap(s);
        if (!server_handover.empty()) record_.handover = std::move(server_handover);
    }
    record_.held_ids = held_.list_held();
    record_.probation = build_id;
    s = save_record_durable();
    if (!s.ok()) {
        if (terminal_drain_) unsaved_server_handover_ = std::move(record_.handover);
        record_.probation.clear();
        record_.handover = prev_ho;
        record_.held_ids = prev_held;
        return abort_swap(s);
    }

    const PairId cid = next_pair_id_++;
    // Window drafts belong to this live transfer, outside the durable boot record.
    s = peer_.start_pair_with_window_handover(cid, build_id, app_dir(build_id),
                                              unsaved_server_handover_.empty() ? record_.handover : unsaved_server_handover_,
                                              rollback_window_handover_, options_.candidate_limits);
    if (!s.ok()) {
        add_shun(build_id, "failed to start: " + s.what, now);
        record_.probation.clear();
        (void)save_record_durable();
        return abort_swap(s);
    }
    if (!(s = held_.lend_to(cid)).ok()) {
        PairId p = cid;
        stop_and_revoke(p);
        add_shun(build_id, "failed to lend held processes: " + s.what, now);
        record_.probation.clear();
        (void)save_record_durable();
        return abort_swap(s);
    }
    clear_cand_state(); cand_pair_ = cid; cand_id_ = build_id;
    check_ = CheckState{}; check_.started_ms = cand_srv_hb_ms_ = cand_win_hb_ms_ = now;
    phase_ = Phase::checking; emit(Step::start_swap, build_id, true); return Status{}; }

Status Supervisor::rollback_to(const std::string& build_id) { sync_external_shuns();
    std::string target = build_id.empty() ? (record_.good_ring.size() >= 2 ? record_.good_ring[1] : record_.last_good) : build_id;
    if (!valid_build_id(target)) return refuse(Code::invalid, "rollback_to " + target + ": invalid build id");
    bool in_ring = (target == record_.last_good);
    for (const auto& g : record_.good_ring) if (g == target) in_ring = true;
    if ((phase_ == Phase::rescue || phase_ == Phase::refused) && in_ring) { if (Status s = validate_candidate("rollback_to", target); !s.ok()) return s;
        const SupervisorRecord prev_record = record_;
        push_good_ring(target);
        record_.rescue_build.clear(); record_.rescue_reason.clear();
        if (Status s = save_record_durable(); !s.ok()) { record_ = prev_record; return s; }
        lg_crash_times_.clear();
        begin_restart_last_good("operator rollback to " + target, monotonic_now_ms());
        if (phase_ == Phase::rescue) return refuse(Code::os, record_.rescue_reason.empty() ? "rollback_to failed into rescue" : record_.rescue_reason);
        return Status{}; } return swap(target); }

Status Supervisor::unshun(const std::string& build_id) { sync_external_shuns();
    for (auto it = record_.shun.begin(); it != record_.shun.end(); ++it) if (it->id == build_id) { record_.shun.erase(it); return save_record_durable(); }
    return refuse(Code::not_found, "unshun " + build_id + ": not on shun list"); }

Status Supervisor::shun(const std::string& build_id, const std::string& reason) {
    if (!valid_build_id(build_id)) {
        return refuse(Code::invalid, "shun " + build_id + ": invalid build id");
    }
    if (build_id == record_.last_good || build_id == cand_id_) {
        return refuse(Code::invalid, "shun " + build_id + ": it runs (last_good or the candidate): roll back instead");
    }
    const SupervisorRecord prev = record_;
    add_shun(build_id, reason, monotonic_now_ms());
    if (Status s = save_record_durable(); !s.ok()) {
        record_ = prev;
        return s;
    }
    return Status{};
}

Status Supervisor::enter_rescue(const std::string& reason) { transition_rescue(record_.last_good, reason.empty() ? "operator opened rescue view" : reason);
    return Status{}; }

void Supervisor::fail_checking_candidate(const std::string& reason, Step obs_step, std::int64_t now,
                                         bool restore_held_owner, bool refused) {
    const std::string failed_id = cand_id_;
    stop_and_revoke(cand_pair_);
    if (!refused) add_shun(failed_id, reason, now);
    record_.probation.clear();
    clear_cand_state();
    if (lg_pair_ != 0 && !peer_.pair_alive(lg_pair_)) {
        stop_and_revoke(lg_pair_);
        lg_idle_ = false;
        emit(Step::lg_idle_crash, record_.last_good);
    }
    if (lg_pair_ == 0) {
        if (swap_from_refused_ && !record_.last_good.empty()) {
            // Back to what the swap was asked from: last_good is tried again until what refuses it is mended.
            (void)save_record_durable();
            refuse_last_good(refused ? reason : std::string(refused_why_), now);
        } else if ((terminal_drain_ || !rollback_window_handover_.empty()) && !record_.last_good.empty()) {
            if (Status s = save_record_durable(); s.ok()) {
                active_pair_ = 0;
                begin_restart_last_good(reason, now);
            } else {
                transition_rescue(failed_id, "failed to persist candidate rollback: " + s.what);
            }
        } else if (refused && !record_.last_good.empty()) {
            // What refused this build may well refuse last_good too: it is tried, and waits on its own words.
            (void)save_record_durable();
            refuse_last_good(reason, now);
        } else {
            transition_rescue(failed_id, reason);
        }
    } else if (Status s = save_record_durable(); !s.ok()) {
        transition_rescue(failed_id, "failed to persist candidate rollback: " + s.what);
    } else {
        // Activation may already have advanced the held manager's app epoch.
        const Status restored = restore_held_owner ? held_.activate(lg_pair_) : Status{};
        if (!restored.ok()) {
            transition_rescue(failed_id, "failed to restore held processes to last_good: " + restored.what);
        } else {
            rollback_window_handover_.clear();
            phase_ = Phase::running;
        }
    }
    emit(obs_step, failed_id, false, reason);
}

void Supervisor::refuse_last_good(const std::string& why, std::int64_t now) {
    stop_and_revoke(lg_pair_);
    active_pair_ = 0; lg_idle_ = false; restart_ready_to_present_ = false; lg_pending_surface_ = 0; lg_has_new_surface_ = false;
    presented_surface_ = 0; peer_.switch_presentation(0, 0, ++record_.next_frame_seq);
    refused_why_ = why; refused_at_ms_ = now; phase_ = Phase::refused;
}

void Supervisor::fail_restart_last_good(const std::string& reason, std::int64_t now) { const std::string failed_lg = record_.last_good;
    stop_and_revoke(lg_pair_);
    active_pair_ = 0; restart_ready_to_present_ = false;
    record_lg_crash(now); const bool to_rescue = crash_loop_reached(now); if (to_rescue) advance_good_ring_or_rescue(failed_lg, reason, now);
    else begin_restart_last_good("retry restart of last_good", now);
    emit(Step::lg_restart_fail, failed_lg, !to_rescue, reason); }

bool Supervisor::handle_check_event(const AppEvent& ev, CheckState& st, bool is_candidate, std::int64_t now, Step& fail_step, std::string& fail_reason) { switch (ev.kind) {
        case AppEvent::Kind::exited: fail_step = Step::cand_crash_check;
            fail_reason = std::string(role_name(ev.role)) + " exited during check (" + format_exit(ev) + ")";
            return false; case AppEvent::Kind::hello: if (!options_.core_version.accepts(ev.version)) { fail_step = Step::cand_hello;
                fail_reason = std::string("incompatible Core.schema version from ") + role_name(ev.role) + ": core " + options_.core_version.str() + ", app needs " + ev.version.req_str();
                return false; } if (ev.min_readable_state_epoch > ev.current_state_epoch) { fail_step = Step::cand_hello;
                fail_reason = std::string("inverted state_epoch in hello from ") + role_name(ev.role);
                return false; } if (is_candidate && !record_.last_good.empty() && (ev.min_readable_state_epoch > 0 || ev.current_state_epoch > 0)) { ManifestInfo lg_mf{};
                if (read_manifest(record_.last_good, lg_mf).ok()) {
                    if (Status es = interface::check_state_epoch_compat(ev.min_readable_state_epoch, ev.current_state_epoch, lg_mf.min_readable_state_epoch, lg_mf.current_state_epoch); !es.ok()) {
                        fail_step = Step::cand_hello; fail_reason = es.what; return false; } } } if (ev.role == AppRole::server) st.server_hello = true;
            if (ev.role == AppRole::window) st.window_hello = true;
            if (st.server_hello && st.window_hello && !st.emitted_hello) { st.emitted_hello = true; if (is_candidate) emit(Step::cand_hello, cand_id_, true); }
            return true;
        case AppEvent::Kind::self_check_passed: st.self_check_ok = true;
            if (is_candidate && !st.emitted_self_check) { st.emitted_self_check = true; emit(Step::cand_self_check, cand_id_, true); }
            return true;
        case AppEvent::Kind::self_check_failed: fail_step = Step::cand_self_check;
            fail_reason = "self-check failed: " + (ev.detail.empty() ? "unspecified" : ev.detail);
            return false;
        case AppEvent::Kind::ready: if (ev.role == AppRole::server) st.server_ready = true;
            if (ev.role == AppRole::window) st.window_ready = true;
            if (st.server_ready && st.window_ready && !st.emitted_ready) { st.emitted_ready = true; if (is_candidate) emit(Step::cand_ready, cand_id_, true); }
            return true;
        case AppEvent::Kind::surface_frame: if (ev.surface_handle != 0) { st.surface_handle = ev.surface_handle; st.frame_number = ev.frame_number; st.has_surface = true;
                if (is_candidate && !st.emitted_surface) { st.emitted_surface = true; emit(Step::cand_surface, cand_id_, true); }
            }
            return true;
        case AppEvent::Kind::open_refused: return true;  // taken before (step)
        case AppEvent::Kind::opening:
            if (st.opening_since_ms == 0) st.opening_since_ms = now;
            if (!st.server_ready) st.opening_heard_ms = now;
            return true;
        case AppEvent::Kind::heartbeat: case AppEvent::Kind::handover:
            return update_peer_event(is_candidate, ev, now, false);
    }
    return true;
}

bool Supervisor::update_peer_event(bool is_cand, const AppEvent& ev, std::int64_t now, bool update_surface) {
    if (ev.kind == AppEvent::Kind::heartbeat) {
        (is_cand ? (ev.role == AppRole::server ? cand_srv_hb_ms_ : cand_win_hb_ms_)
                 : (ev.role == AppRole::server ? lg_srv_hb_ms_ : lg_win_hb_ms_)) = now;
        return true;
    }
    if (update_surface && ev.kind == AppEvent::Kind::surface_frame && ev.surface_handle != 0) {
        (is_cand ? cand_pending_surface_ : lg_pending_surface_) = ev.surface_handle;
        (is_cand ? cand_has_new_surface_ : lg_has_new_surface_) = true;
        return true;
    }
    if (ev.kind == AppEvent::Kind::handover && !ev.bytes.empty()) {
        if (is_cand) cand_handover_ = ev.bytes;
        else {
            const auto prev = record_.handover;
            record_.handover = ev.bytes;
            if (!save_record_durable().ok()) record_.handover = prev;
        }
        return true;
    }
    return false;
}

Status Supervisor::step() {
    const std::int64_t now = monotonic_now_ms();
    // No re-read of the record each frame (it read both 3 MiB slots under the record's lock, about 60 times a second,
    // and held off every CLI verb): a running daemon's changes come over its control channel, and each save still
    // merges what is on disk (sync_external_shuns, and the held processes in FileRecordStore::save).
    std::vector<AppEvent> events;
    peer_.poll_events(events);

    if (phase_ == Phase::checking || phase_ == Phase::ready_to_switch || phase_ == Phase::probation || phase_ == Phase::rollback_pending) {
        for (const AppEvent& ev : events) {
            if (lg_pair_ == 0 || ev.pair != lg_pair_) continue;
            if (ev.kind == AppEvent::Kind::exited || ev.kind == AppEvent::Kind::self_check_failed) {
                stop_and_revoke(lg_pair_); lg_idle_ = false;
                if (active_pair_ != cand_pair_) active_pair_ = 0;
                emit(Step::lg_idle_crash, record_.last_good);
            } else if (ev.kind == AppEvent::Kind::heartbeat || active_pair_ == lg_pair_) {
                // Last-good stays idle through the rollback frame boundary.
                update_peer_event(false, ev, now, active_pair_ == lg_pair_);
            }
        }
        if (lg_pair_ != 0) {
            const bool check_hb = options_.monitor_idle_heartbeats;
            const bool hb_dead = check_hb && (elapsed_at_least(now, lg_srv_hb_ms_, options_.heartbeat_timeout_ms) ||
                                              elapsed_at_least(now, lg_win_hb_ms_, options_.heartbeat_timeout_ms));
            if (!peer_.pair_alive(lg_pair_) || hb_dead) {
                stop_and_revoke(lg_pair_); lg_idle_ = false;
                if (active_pair_ != cand_pair_) active_pair_ = 0;
                emit(Step::lg_idle_crash, record_.last_good);
            }
        }
    }

    auto frame_fallback_due = [&]() {
        return options_.headless || elapsed_at_least(now, frame_wait_since_ms_, std::max<std::int64_t>(1, options_.max_frame_wait_ms));
    };

    // Shown while nothing else is (rescue/render.cpp): a server opens a large store, and none serves meanwhile.
    opening_ms_ = (phase_ == Phase::restarting_last_good || phase_ == Phase::checking) && active_pair_ == 0 && check_.opening_since_ms != 0 && !check_.server_ready
                      ? now - check_.opening_since_ms
                      : 0;
    switch (phase_) {
        case Phase::stopped: case Phase::rescue: return Status{};
        case Phase::refused:
            if (elapsed_at_least(now, refused_at_ms_, options_.refused_retry_ms)) {
                begin_restart_last_good("its open was refused; tried again", now);
                emit(Step::lg_retry, record_.last_good);
            }
            return Status{};

        case Phase::checking: {
            for (const AppEvent& ev : events) {
                if (ev.pair != cand_pair_) continue;
                if (ev.kind == AppEvent::Kind::open_refused) {
                    fail_checking_candidate("its open was refused: " + ev.detail, Step::cand_refused, now, false, true);
                    return Status{};
                }
                Step fail_step = Step::cand_crash_check; std::string why;
                if (!handle_check_event(ev, check_, true, now, fail_step, why)) { fail_checking_candidate(why, fail_step, now); return Status{}; }
            }
            if (check_.ready()) {
                phase_ = Phase::ready_to_switch; frame_wait_since_ms_ = cand_srv_hb_ms_ = cand_win_hb_ms_ = now;
                emit(Step::finish_check, cand_id_);
                if (options_.headless) perform_frame_switch(now);
                return Status{};
            }
            if (elapsed_at_least(now, check_.waits_from_ms(), options_.check_timeout_ms)) {
                std::string missing;
                if (!check_.server_hello || !check_.window_hello) missing += " hello";
                if (!check_.self_check_ok) missing += " self_check";
                if (!check_.server_ready || !check_.window_ready) missing += " ready";
                if (!check_.has_surface) missing += " surface";
                fail_checking_candidate("candidate timed out during startup check (missing:" + missing + ")", Step::check_timeout, now);
            }
            return Status{};
        }

        case Phase::ready_to_switch: {
            for (const AppEvent& ev : events) {
                if (ev.pair != cand_pair_) continue;
                if (ev.kind == AppEvent::Kind::exited) {
                    fail_checking_candidate("candidate exited before frame-boundary switch (" + format_exit(ev) + ")", Step::cand_crash_before_switch, now);
                    return Status{};
                }
                if (ev.kind == AppEvent::Kind::self_check_failed) { fail_checking_candidate("self-check failed before switch: " + ev.detail, Step::cand_self_check, now); return Status{}; }
                if (ev.kind == AppEvent::Kind::surface_frame && ev.surface_handle != 0) check_.surface_handle = ev.surface_handle;
                else update_peer_event(true, ev, now, false);
            }
            if (elapsed_at_least(now, cand_srv_hb_ms_, options_.heartbeat_timeout_ms) || elapsed_at_least(now, cand_win_hb_ms_, options_.heartbeat_timeout_ms)) {
                fail_checking_candidate("candidate heartbeat stalled waiting for frame switch", Step::cand_crash_before_switch, now);
                return Status{};
            }
            if (frame_fallback_due()) perform_frame_switch(now);
            return Status{};
        }

        case Phase::probation: {
            for (const AppEvent& ev : events) {
                if (ev.pair != cand_pair_) continue;
                if (ev.kind == AppEvent::Kind::exited) {
                    begin_probation_rollback(std::string(role_name(ev.role)) + " exited during probation (" + format_exit(ev) + ")", Step::cand_crash_probation, now);
                    return Status{};
                }
                if (ev.kind == AppEvent::Kind::self_check_failed) {
                    begin_probation_rollback("self-check failed during probation: " + ev.detail, Step::cand_crash_probation, now);
                    return Status{};
                }
                update_peer_event(true, ev, now, true);
            }
            const bool srv_stalled = elapsed_at_least(now, cand_srv_hb_ms_, options_.heartbeat_timeout_ms);
            const bool win_stalled = elapsed_at_least(now, cand_win_hb_ms_, options_.heartbeat_timeout_ms);
            if (srv_stalled || win_stalled) {
                const std::string who = (srv_stalled && win_stalled) ? "server+window" : (srv_stalled ? "server" : "window");
                const std::string why = who + " heartbeat stalled during probation";
                emit(Step::cand_hb_stall, cand_id_, false, why);
                begin_probation_rollback(why, Step::probation_hb_timeout, now);
                return Status{};
            }
            if (elapsed_at_least(now, probation_started_ms_, options_.probation_ms) && now >= promote_retry_at_ms_) {
                if (promote_retry_at_ms_ == 0) {
                    emit(Step::probation_advance, cand_id_);
                }
                SupervisorRecord saved = record_, promoted = record_;
                promoted.last_good = cand_id_;
                erase_str(promoted.good_ring, cand_id_);
                promoted.good_ring.insert(promoted.good_ring.begin(), cand_id_);
                if (promoted.good_ring.size() > kMaxGoodRing) promoted.good_ring.resize(kMaxGoodRing);
                promoted.probation.clear(); promoted.rescue_build.clear(); promoted.rescue_reason.clear();
                promoted.held_ids = held_.list_held();
                if (!cand_handover_.empty()) promoted.handover = cand_handover_;
                record_ = promoted;
                Status s = save_record_durable();
                if (!s.ok()) {
                    // The promotion's save failed (a full disk, the record's lock held): the candidate stays in
                    // probation and the save is tried again in a second; nothing ends the daemon for it.
                    record_ = std::move(saved);
                    promote_retry_at_ms_ = now + std::min<std::int64_t>(options_.probation_ms, 1000);
                    emit(Step::promote_retry, cand_id_, false, s.what);
                    return s;
                }
                stop_and_revoke(lg_pair_);
                rollback_window_handover_.clear();
                unsaved_server_handover_.clear();
                lg_pair_ = cand_pair_; cand_pair_ = 0;
                lg_surface_ = cand_pending_surface_ != 0 ? cand_pending_surface_ : check_.surface_handle;
                presented_surface_ = lg_surface_; active_pair_ = lg_pair_; lg_idle_ = false;
                clear_cand_state(); lg_pending_surface_ = 0; lg_has_new_surface_ = false;
                lg_srv_hb_ms_ = lg_win_hb_ms_ = now; lg_crash_times_.clear();
                phase_ = Phase::running;
                emit(Step::promote, record_.last_good);
            }
            return Status{};
        }

        case Phase::rollback_pending:
            if (frame_fallback_due()) perform_frame_rollback(now);
            return Status{};

        case Phase::running: {
            bool lg_died = false; std::string death_why;
            for (const AppEvent& ev : events) {
                if (ev.pair != lg_pair_) continue;
                if (ev.kind == AppEvent::Kind::exited) {
                    lg_died = true; death_why = std::string(role_name(ev.role)) + " exited (" + format_exit(ev) + ")";
                    break;
                }
                update_peer_event(false, ev, now, true);
            }
            if (!lg_died && options_.monitor_running_heartbeats && lg_pair_ != 0) {
                if (elapsed_at_least(now, lg_srv_hb_ms_, options_.heartbeat_timeout_ms)) { lg_died = true; death_why = "last_good server heartbeat stalled"; }
                else if (elapsed_at_least(now, lg_win_hb_ms_, options_.heartbeat_timeout_ms)) { lg_died = true; death_why = "last_good window heartbeat stalled"; }
            }
            if (lg_died && lg_pair_ != 0) {
                const std::string failed_lg = record_.last_good;
                stop_and_revoke(lg_pair_); active_pair_ = 0;
                record_lg_crash(now);
                const bool to_rescue = crash_loop_reached(now);
                if (to_rescue) advance_good_ring_or_rescue(failed_lg, death_why, now);
                else begin_restart_last_good(death_why, monotonic_now_ms());
                emit(Step::lg_crash, failed_lg, !to_rescue, death_why);
            }
            return Status{};
        }

        case Phase::restarting_last_good: {
            for (const AppEvent& ev : events) {
                if (ev.kind != AppEvent::Kind::open_refused || ev.pair != lg_pair_ || lg_pair_ == 0) continue;
                // It came as far as its open: starts that failed before (a busy machine, a try every few seconds) are no crash loop.
                lg_crash_times_.clear();
                refuse_last_good(ev.detail.empty() ? "it did not say why" : ev.detail, now);
                emit(Step::lg_refused, record_.last_good, false, refused_why_);
                return Status{};
            }
            if (!pending_start_fail_.empty()) {
                const std::string why = std::move(pending_start_fail_);
                pending_start_fail_.clear();
                fail_restart_last_good(why, now);
                return Status{};
            }
            if (restart_ready_to_present_) {
                for (const AppEvent& ev : events) {
                    if (ev.pair != lg_pair_) continue;
                    if (ev.kind == AppEvent::Kind::exited) { fail_restart_last_good("last_good exited before frame switch (" + format_exit(ev) + ")", now); return Status{}; }
                    if (ev.kind == AppEvent::Kind::heartbeat) (ev.role == AppRole::server ? lg_srv_hb_ms_ : lg_win_hb_ms_) = now;
                }
                if (frame_fallback_due()) perform_restart_present(now);
                return Status{};
            }
            for (const AppEvent& ev : events) {
                if (ev.pair != lg_pair_) continue;
                Step fail_step = Step::lg_restart_fail; std::string why;
                if (!handle_check_event(ev, check_, false, now, fail_step, why)) { fail_restart_last_good(why, now); return Status{}; }
            }
            if (check_.ready()) {
                restart_ready_to_present_ = true; frame_wait_since_ms_ = now;
                emit(Step::lg_restart_ready, record_.last_good);
                if (options_.headless) perform_restart_present(now);
                return Status{};
            }
            if (elapsed_at_least(now, check_.waits_from_ms(), options_.check_timeout_ms)) fail_restart_last_good("last_good timed out during startup check", now);
            return Status{};
        }
    }
    return Status{};
}

void Supervisor::perform_frame_switch(std::int64_t now) {
    if (Status s = held_.activate(cand_pair_); !s.ok()) {
        fail_checking_candidate("failed to activate held processes: " + s.what, Step::cand_crash_before_switch, now,
                                true);
        return;
    }
    cand_pending_surface_ = check_.surface_handle;
    peer_.switch_presentation(cand_pair_, cand_pending_surface_, ++record_.next_frame_seq);
    presented_surface_ = cand_pending_surface_; cand_has_new_surface_ = false;
    if (lg_pair_ != 0) { peer_.set_idle(lg_pair_, true); lg_idle_ = true; }
    active_pair_ = cand_pair_;
    cand_srv_hb_ms_ = cand_win_hb_ms_ = probation_started_ms_ = now; promote_retry_at_ms_ = 0;
    phase_ = Phase::probation;
    if (fault_early_promote_) { push_good_ring(cand_id_); record_.probation.clear(); (void)save_record_durable(); }
    emit(Step::frame_switch, cand_id_);
    peer_.send_frame_tick(cand_pair_, record_.next_frame_seq);
}

void Supervisor::begin_probation_rollback(const std::string& why, Step step, std::int64_t now) {
    const std::string failed_id = cand_id_;
    stop_and_revoke(cand_pair_);
    pending_fail_id_ = failed_id; pending_fail_reason_ = why;
    phase_ = Phase::rollback_pending; frame_wait_since_ms_ = now;
    emit(step, failed_id, false, why);
    if (options_.headless) perform_frame_rollback(now);
}
void Supervisor::present_pending(PairId pair, std::uint64_t& pending, bool& has_new, std::uint64_t* dst, bool clear_pending) {
    if (pair == 0) return;
    if (has_new && pending != 0) {
        if (dst) *dst = pending;
        peer_.switch_presentation(pair, pending, ++record_.next_frame_seq);
        presented_surface_ = pending;
        if (clear_pending) pending = 0;
        has_new = false;
    }
    peer_.send_frame_tick(pair, record_.next_frame_seq);
}
void Supervisor::perform_frame_rollback(std::int64_t now) {
    const std::string failed_id = pending_fail_id_, failed_why = pending_fail_reason_;
    if (!failed_id.empty()) add_shun(failed_id, failed_why, now);
    record_.probation.clear(); clear_cand_state(); pending_fail_id_.clear(); pending_fail_reason_.clear();
    if (lg_pair_ != 0 && !peer_.pair_alive(lg_pair_)) {
        stop_and_revoke(lg_pair_); lg_idle_ = false;
        emit(Step::lg_idle_crash, record_.last_good);
    }
    if (lg_pair_ != 0) {
        Status rs = save_record_durable();
        if (rs.ok()) rs = held_.activate(lg_pair_);
        if (!rs.ok()) { active_pair_ = 0; transition_rescue(failed_id, "warm rollback failed: " + rs.what); emit(Step::frame_rollback, record_.last_good); return; }
        rollback_window_handover_.clear();
        peer_.set_idle(lg_pair_, false);
        activate_lg(lg_surface_, now);
        emit(Step::frame_rollback, record_.last_good);
        peer_.send_frame_tick(lg_pair_, record_.next_frame_seq);
    } else if (terminal_drain_ && !record_.last_good.empty()) {
        active_pair_ = 0;
        (void)save_record_durable();
        begin_restart_last_good(failed_why, now);
        emit(Step::frame_rollback, record_.last_good);
    } else if (swap_from_refused_ && !record_.last_good.empty()) {
        (void)save_record_durable();
        refuse_last_good(std::string(refused_why_), now);
        emit(Step::frame_rollback, record_.last_good);
    } else if (!swap_from_running_ || record_.last_good.empty()) {
        active_pair_ = 0; transition_rescue(failed_id, failed_why); emit(Step::frame_rollback, record_.last_good);
    } else {
        const std::string failed_lg = record_.last_good;
        active_pair_ = 0; record_lg_crash(now);
        if (crash_loop_reached(now)) advance_good_ring_or_rescue(failed_lg, "last_good died while idle and crash-looped", now);
        else { (void)save_record_durable(); begin_restart_last_good("last_good died while idle during probation", now); }
        emit(Step::frame_rollback, record_.last_good);
    }
}

void Supervisor::activate_lg(std::uint64_t surf, std::int64_t now) {
    peer_.switch_presentation(lg_pair_, surf, ++record_.next_frame_seq);
    presented_surface_ = surf; active_pair_ = lg_pair_; lg_idle_ = false;
    lg_srv_hb_ms_ = lg_win_hb_ms_ = now; phase_ = Phase::running;
}

void Supervisor::perform_restart_present(std::int64_t now) {
    if (!restart_ready_to_present_ || lg_pair_ == 0) return;
    if (Status s = held_.activate(lg_pair_); !s.ok()) { fail_restart_last_good("failed to activate held processes: " + s.what, now); return; }
    rollback_window_handover_.clear();
    unsaved_server_handover_.clear();
    lg_surface_ = check_.surface_handle; restart_ready_to_present_ = false;
    activate_lg(lg_surface_, now);
    emit(Step::lg_restart_present, record_.last_good);
}

void Supervisor::on_frame_tick() {
    const std::int64_t now = monotonic_now_ms();
    switch (phase_) {
        case Phase::stopped: case Phase::rescue: case Phase::refused: return;
        case Phase::ready_to_switch: perform_frame_switch(now); return;
        case Phase::rollback_pending: perform_frame_rollback(now); return;
        case Phase::restarting_last_good: perform_restart_present(now); if (lg_pair_ != 0) peer_.send_frame_tick(lg_pair_, record_.next_frame_seq); return;
        case Phase::checking: present_pending(lg_pair_, lg_pending_surface_, lg_has_new_surface_, &lg_surface_, false); if (cand_pair_ != 0) peer_.send_frame_tick(cand_pair_, record_.next_frame_seq + 1); return;
        case Phase::probation: present_pending(cand_pair_, cand_pending_surface_, cand_has_new_surface_, nullptr, false); return;
        case Phase::running: present_pending(lg_pair_, lg_pending_surface_, lg_has_new_surface_, &lg_surface_, true); return;
    }
}

StatusSnapshot Supervisor::snapshot() const {
    StatusSnapshot s;
    s.phase = phase_; s.last_good = record_.last_good; s.good_ring = record_.good_ring; s.candidate = cand_id_;
    s.rescue_build = record_.rescue_build; s.rescue_reason = record_.rescue_reason;
    if (phase_ == Phase::refused) {
        s.rescue_build = record_.last_good;
        s.rescue_reason = "refused to open, tried again every " + std::to_string(options_.refused_retry_ms / 1000) + " s: " + refused_why_;
    }
    if (phase_ == Phase::restarting_last_good || phase_ == Phase::checking) s.opening_ms = opening_ms_;
    s.active_slot = (phase_ == Phase::probation || phase_ == Phase::rollback_pending) ? ActiveSlot::candidate
                  : ((active_pair_ != 0 && active_pair_ == lg_pair_) ? ActiveSlot::last_good : ActiveSlot::none);
    s.active_pair = active_pair_; s.last_good_pair = lg_pair_; s.candidate_pair = cand_pair_;
    s.presented_surface = presented_surface_; s.next_frame_seq = record_.next_frame_seq; s.last_good_idle = lg_idle_;
    s.shun_count = record_.shun.size(); s.lg_crashes_in_window = lg_crash_times_.size(); s.handover = record_.handover;
    return s;
}

}  // namespace nexus::core::supervisor
