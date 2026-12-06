// nexus core, layer 7: paired (app server, app window) swap state machine and survival recovery.
#include "supervisor/supervisor.h"
#include <limits>

#include "interface/interface.h"

namespace nexus::core::supervisor {

namespace {

std::int64_t saturating_add(std::int64_t a, std::int64_t b) {
    if (b > 0 && a > std::numeric_limits<std::int64_t>::max() - b) return std::numeric_limits<std::int64_t>::max();
    if (b < 0 && a < std::numeric_limits<std::int64_t>::min() - b) return std::numeric_limits<std::int64_t>::min();
    return a + b;
}

bool elapsed_at_least(std::int64_t now, std::int64_t since, std::int64_t threshold) {
    if (threshold <= 0) return true;
    return now >= since && (static_cast<std::uint64_t>(now) - static_cast<std::uint64_t>(since)) >= static_cast<std::uint64_t>(threshold);
}

Status refuse(Code code, const std::string& what) {
    Status s;
    s.code = code;
    s.what = what;
    return s;
}

std::string format_exit(const platform::ExitStatus& st) {
    return (st.signaled ? "signal " : "exit code ") + std::to_string(st.code);
}

const char* role_name(AppRole role) { return role == AppRole::server ? "server" : "window"; }

}  // namespace

Supervisor::Supervisor(std::string root, RecordStore& store, HeldHost& held, AppPeer& peer, boot::Clock& clock,
                       Options options, PackageVerifier& verifier, Observer* observer)
    : root_(std::move(root)),
      store_(store),
      held_(held),
      peer_(peer),
      clock_(clock),
      options_(options),
      verifier_(verifier),
      observer_(observer) {}

std::int64_t Supervisor::monotonic_now_ms() {
    const std::int64_t raw = clock_.now_ms();
    if (!has_clock_ms_ || raw > last_clock_ms_) {
        last_clock_ms_ = raw;
        has_clock_ms_ = true;
    }
    return last_clock_ms_;
}

std::string Supervisor::app_dir(const std::string& build_id) const { return root_ + "/apps/" + build_id; }

bool Supervisor::placed_on_disk(const std::string& build_id) const { return store_.build_placed(root_, build_id); }

Status Supervisor::read_manifest(const std::string& build_id, ManifestInfo& out) const {
    return store_.read_build_manifest_info(root_, build_id, out);
}

Status Supervisor::verify_placed(const std::string& build_id) const {
    return store_.verify_build_placed(root_, build_id, verifier_);
}

bool Supervisor::is_shunned(const std::string& build_id, std::string* reason) const {
    for (const ShunEntry& e : record_.shun) {
        if (e.id == build_id) {
            if (reason != nullptr) *reason = e.reason;
            return true;
        }
    }
    return false;
}

void Supervisor::add_shun(const std::string& build_id, const std::string& reason, std::int64_t now) {
    if (build_id.empty() || build_id == record_.last_good) return;
    for (auto it = record_.good_ring.begin(); it != record_.good_ring.end();) {
        if (*it == build_id) it = record_.good_ring.erase(it); else ++it;
    }
    for (ShunEntry& e : record_.shun) {
        if (e.id == build_id) {
            e.reason = reason;
            e.at_ms = now;
            return;
        }
    }
    record_.shun.push_back(ShunEntry{build_id, reason, now});
}

void Supervisor::push_good_ring(const std::string& build_id) {
    if (build_id.empty()) return;
    for (auto it = record_.good_ring.begin(); it != record_.good_ring.end();) {
        if (*it == build_id) it = record_.good_ring.erase(it); else ++it;
    }
    record_.good_ring.insert(record_.good_ring.begin(), build_id);
    if (record_.good_ring.size() > kMaxGoodRing) record_.good_ring.resize(kMaxGoodRing);
    record_.last_good = build_id;
}

Status Supervisor::save_record_durable() {
    platform::EmergencyFdReserve::ScopedLoan loan(fd_reserve_, 4);
    Status s = store_.save(record_);
    if (platform::is_no_space(s)) {
        bool rel = false;
        if (record::release_ballast(root_, &rel).ok() && rel) {
            s = store_.save(record_);
        }
    }
    return s;
}

void Supervisor::emit(Step s, const std::string& id, bool flag, const std::string& detail) {
    if (observer_ != nullptr) observer_->on_step(s, id, flag, detail);
}

void Supervisor::record_lg_crash(std::int64_t now) {
    std::vector<std::int64_t> kept;
    for (std::int64_t ts : lg_crash_times_) {
        if (!elapsed_at_least(now, ts, options_.crash_loop_window_ms)) kept.push_back(ts);
    }
    kept.push_back(now);
    lg_crash_times_ = std::move(kept);
}

bool Supervisor::crash_loop_reached(std::int64_t) {
    return static_cast<int>(lg_crash_times_.size()) >= options_.crash_loop_limit;
}

void Supervisor::transition_rescue(const std::string& build_id, const std::string& reason, bool persist_record) {
    if (cand_pair_ != 0) {
        (void)peer_.stop_pair(cand_pair_);  // best-effort teardown entering rescue
        held_.revoke(cand_pair_);
        cand_pair_ = 0;
    }
    if (lg_pair_ != 0) {
        (void)peer_.stop_pair(lg_pair_);  // best-effort teardown entering rescue
        held_.revoke(lg_pair_);
        lg_pair_ = 0;
    }
    active_pair_ = 0;
    lg_idle_ = false;
    cand_id_.clear();
    cand_handover_.clear();
    cand_pending_surface_ = 0;
    cand_has_new_surface_ = false;
    lg_pending_surface_ = 0;
    lg_has_new_surface_ = false;
    restart_ready_to_present_ = false;
    presented_surface_ = 0;
    peer_.switch_presentation(0, 0, ++record_.next_frame_seq);
    record_.probation.clear();
    record_.rescue_build = build_id;
    record_.rescue_reason = reason;
    if (persist_record) (void)save_record_durable();
    phase_ = Phase::rescue;
}

void Supervisor::advance_good_ring_or_rescue(const std::string& failing_id, const std::string& reason,
                                             std::int64_t now) {
    ManifestInfo failing_mf{};
    const bool have_failing_mf = !failing_id.empty() && read_manifest(failing_id, failing_mf).ok();
    if (!failing_id.empty()) {
        for (auto it = record_.good_ring.begin(); it != record_.good_ring.end();) {
            if (*it == failing_id) it = record_.good_ring.erase(it); else ++it;
        }
        if (record_.last_good == failing_id) record_.last_good.clear();
        add_shun(failing_id, "last_good crash-looped: " + reason, now);
    }
    while (!record_.good_ring.empty()) {
        const std::string fb = record_.good_ring.front();
        ManifestInfo fb_mf{};
        const bool ok = !is_shunned(fb) && placed_on_disk(fb) && read_manifest(fb, fb_mf).ok() &&
                        options_.core_version.accepts(fb_mf.schema) && verify_placed(fb).ok() &&
                        (!have_failing_mf ||
                         interface::check_state_epoch_compat(failing_mf.min_readable_state_epoch,
                                                             failing_mf.current_state_epoch,
                                                             fb_mf.min_readable_state_epoch,
                                                             fb_mf.current_state_epoch)
                             .ok());
        if (ok) {
            record_.last_good = fb;
            lg_crash_times_.clear();
            Status ss = save_record_durable();
            if (!ss.ok()) {
                transition_rescue(fb, "failed to persist ring step-back: " + ss.what);
                return;
            }
            begin_restart_last_good("step back good_ring to " + fb, now);
            emit(Step::ring_step_back, fb, true, reason);
            return;
        }
        record_.good_ring.erase(record_.good_ring.begin());
    }
    record_.last_good.clear();
    transition_rescue(failing_id,
                      "last_good crash-looped (" + std::to_string(lg_crash_times_.size()) + " times): " + reason);
}

Status Supervisor::validate_options() const {
    if (options_.core_version.major == 0) return refuse(Code::invalid, "supervisor: core_version major must be >= 1");
    if (options_.check_timeout_ms <= 0 || options_.probation_ms <= 0 || options_.heartbeat_timeout_ms <= 0) {
        return refuse(Code::invalid, "supervisor: timeouts must be positive");
    }
    if (options_.crash_loop_window_ms < 0 || options_.crash_loop_limit <= 0 || options_.max_frame_wait_ms < 0) {
        return refuse(Code::invalid, "supervisor: crash loop / frame wait limits out of range");
    }
    return Status{};
}

Status Supervisor::place(const AppPackage& pkg, std::string& out_id) {
    if (Status vs = validate_options(); !vs.ok()) return vs;
    Status s = place_package(root_, store_, verifier_, pkg, out_id);
    if (s.ok()) emit(Step::place, out_id);
    return s;
}

Status Supervisor::start() {
    if (Status vs = validate_options(); !vs.ok()) return vs;
    if (options_.emergency_fd_reserve > 0) {
        (void)fd_reserve_.reserve(options_.emergency_fd_reserve);
    }
    SupervisorRecord loaded;
    Status s = store_.load(loaded);
    if (!s.ok()) {
        record_ = SupervisorRecord{};
        transition_rescue("", "failed to load supervisor record: " + s.what, false);
        return s;
    }
    record_ = std::move(loaded);
    if (!record_.last_good.empty() && record_.good_ring.empty()) {
        record_.good_ring.push_back(record_.last_good);
    }
    lg_pair_ = 0;
    cand_pair_ = 0;
    active_pair_ = 0;
    cand_id_.clear();
    lg_idle_ = false;
    presented_surface_ = 0;
    lg_surface_ = 0;
    lg_pending_surface_ = 0;
    lg_has_new_surface_ = false;
    cand_pending_surface_ = 0;
    cand_has_new_surface_ = false;
    cand_handover_.clear();
    restart_ready_to_present_ = false;
    pending_fail_id_.clear();
    pending_fail_reason_.clear();
    lg_crash_times_.clear();

    has_clock_ms_ = false;
    const std::int64_t now = monotonic_now_ms();
    if (!record_.probation.empty()) {
        const std::string interrupted = record_.probation;
        if (interrupted != record_.last_good) {
            add_shun(interrupted, "interrupted during swap/probation before promotion", now);
        }
        record_.probation.clear();
        (void)save_record_durable();
    }

    if (record_.last_good.empty()) {
        transition_rescue("", "no last_good application build recorded");
        return Status{};
    }
    auto unusable_reason = [&](const std::string& id, std::string& why_out) -> bool {
        if (is_shunned(id, &why_out)) {
            why_out = "last_good build is shunned: " + why_out;
            return true;
        }
        if (!placed_on_disk(id)) {
            why_out = "last_good build is missing under apps/";
            return true;
        }
        ManifestInfo mf{};
        Status ms = read_manifest(id, mf);
        if (!ms.ok() || !options_.core_version.accepts(mf.schema)) {
            why_out = ms.ok() ? "incompatible last_good Core.schema: core " + options_.core_version.str() +
                                    ", app needs " + mf.schema.req_str()
                              : ms.what;
            return true;
        }
        Status vs = verify_placed(id);
        if (!vs.ok()) {
            why_out = "last_good signature verification failed: " + vs.what;
            return true;
        }
        return false;
    };

    std::string why;
    if (unusable_reason(record_.last_good, why)) {
        const std::string first_bad = record_.last_good;
        if (!record_.good_ring.empty() && record_.good_ring.front() == first_bad) {
            record_.good_ring.erase(record_.good_ring.begin());
        }
        while (!record_.good_ring.empty()) {
            const std::string fb = record_.good_ring.front();
            std::string fb_why;
            if (!unusable_reason(fb, fb_why)) {
                record_.last_good = fb;
                (void)save_record_durable();
                begin_restart_last_good("fallback in good_ring at startup", now);
                emit(Step::ring_step_back, fb, true, why);
                return Status{};
            }
            record_.good_ring.erase(record_.good_ring.begin());
        }
        transition_rescue(first_bad, why);
        return Status{};
    }

    begin_restart_last_good("initial startup of last_good", now);
    return Status{};
}

void Supervisor::begin_restart_last_good(const std::string& reason, std::int64_t now) {
    (void)reason;
    const PairId pid = next_pair_id_++;
    Status s = peer_.start_pair_limited(pid, record_.last_good, app_dir(record_.last_good), record_.handover,
                                        options_.candidate_limits);
    if (!s.ok()) {
        record_lg_crash(now);
        if (crash_loop_reached(now)) {
            advance_good_ring_or_rescue(record_.last_good, "last_good failed to start: " + s.what, now);
        } else {
            transition_rescue(record_.last_good, "last_good failed to start: " + s.what);
        }
        return;
    }
    s = held_.lend_to(pid);
    if (!s.ok()) {
        (void)peer_.stop_pair(pid);  // best-effort cleanup after lend failure
        held_.revoke(pid);
        transition_rescue(record_.last_good, "failed to lend held processes to last_good: " + s.what);
        return;
    }
    lg_pair_ = pid;
    lg_idle_ = false;
    restart_ready_to_present_ = false;
    check_ = CheckState{};
    check_.started_ms = now;
    lg_srv_hb_ms_ = now;
    lg_win_hb_ms_ = now;
    phase_ = Phase::restarting_last_good;
}

Status Supervisor::swap(const std::string& build_id) {
    if (Status vs = validate_options(); !vs.ok()) return vs;
    if (!valid_build_id(build_id)) {
        return refuse(Code::invalid, "swap " + build_id + ": invalid build id");
    }
    if (phase_ != Phase::running && phase_ != Phase::rescue) {
        return refuse(Code::busy, "swap " + build_id + ": supervisor is not idle");
    }
    std::string shun_why;
    if (is_shunned(build_id, &shun_why)) {
        return refuse(Code::invalid, "swap " + build_id + ": build is shunned (" + shun_why + ")");
    }
    if (build_id == record_.last_good) {
        return refuse(Code::exists,
                      phase_ == Phase::rescue
                          ? "swap " + build_id + ": is already last_good (use rollback_to to restart from rescue)"
                          : "swap " + build_id + ": already running as last_good");
    }
    if (!placed_on_disk(build_id)) {
        return refuse(Code::not_found, "swap " + build_id + ": build is not placed under apps/");
    }
    ManifestInfo mf{};
    Status s = read_manifest(build_id, mf);
    if (!s.ok()) return s;
    if (!options_.core_version.accepts(mf.schema)) {
        return refuse(Code::invalid, "swap " + build_id + ": incompatible Core.schema version: core " +
                                         options_.core_version.str() + ", app needs " + mf.schema.req_str());
    }
    if (!record_.last_good.empty()) {
        ManifestInfo lg_mf{};
        if (read_manifest(record_.last_good, lg_mf).ok()) {
            s = interface::check_state_epoch_compat(mf.min_readable_state_epoch, mf.current_state_epoch,
                                                    lg_mf.min_readable_state_epoch, lg_mf.current_state_epoch);
            if (!s.ok()) return s;
        }
    }
    s = verify_placed(build_id);
    if (!s.ok()) return s;

    const std::int64_t now = monotonic_now_ms();
    if (lg_pair_ != 0) {
        std::vector<std::uint8_t> ho;
        if (peer_.request_handover(lg_pair_, ho).ok() && !ho.empty()) {
            record_.handover = std::move(ho);
        }
    }
    record_.held_ids = held_.list_held();
    record_.probation = build_id;
    s = save_record_durable();
    if (!s.ok()) {
        record_.probation.clear();
        return s;
    }

    const PairId cid = next_pair_id_++;
    s = peer_.start_pair_limited(cid, build_id, app_dir(build_id), record_.handover, options_.candidate_limits);
    if (!s.ok()) {
        add_shun(build_id, "failed to start: " + s.what, now);
        record_.probation.clear();
        (void)save_record_durable();
        return s;
    }
    s = held_.lend_to(cid);
    if (!s.ok()) {
        (void)peer_.stop_pair(cid);  // best-effort cleanup after lend failure
        held_.revoke(cid);
        add_shun(build_id, "failed to lend held processes: " + s.what, now);
        record_.probation.clear();
        (void)save_record_durable();
        return s;
    }

    cand_pair_ = cid;
    cand_id_ = build_id;
    cand_pending_surface_ = 0;
    cand_has_new_surface_ = false;
    cand_handover_.clear();
    check_ = CheckState{};
    check_.started_ms = now;
    cand_srv_hb_ms_ = now;
    cand_win_hb_ms_ = now;
    swap_from_running_ = (lg_pair_ != 0);
    phase_ = Phase::checking;
    emit(Step::start_swap, build_id, true);
    return Status{};
}

Status Supervisor::rollback_to(const std::string& build_id) {
    std::string target = build_id;
    if (target.empty()) {
        if (record_.good_ring.size() >= 2) target = record_.good_ring[1];
        else target = record_.last_good;
    }
    if (!valid_build_id(target)) {
        return refuse(Code::invalid, "rollback_to " + target + ": invalid build id");
    }
    bool in_ring = (target == record_.last_good);
    for (const auto& g : record_.good_ring) if (g == target) in_ring = true;
    if (phase_ == Phase::rescue && in_ring) {
        std::string shun_why;
        if (is_shunned(target, &shun_why)) {
            return refuse(Code::invalid, "rollback_to " + target + ": shunned (" + shun_why + ")");
        }
        if (!placed_on_disk(target)) {
            return refuse(Code::not_found, "rollback_to " + target + ": build missing under apps/");
        }
        ManifestInfo mf{};
        Status s = read_manifest(target, mf);
        if (!s.ok()) return s;
        if (!options_.core_version.accepts(mf.schema)) {
            return refuse(Code::invalid, "rollback_to " + target + ": incompatible Core.schema");
        }
        s = verify_placed(target);
        if (!s.ok()) return s;
        const SupervisorRecord prev_record = record_;
        push_good_ring(target);
        record_.rescue_build.clear();
        record_.rescue_reason.clear();
        s = save_record_durable();
        if (!s.ok()) {
            record_ = prev_record;
            return s;
        }
        lg_crash_times_.clear();
        begin_restart_last_good("operator rollback to " + target, monotonic_now_ms());
        if (phase_ == Phase::rescue) {
            return refuse(Code::os, record_.rescue_reason.empty() ? "rollback_to failed into rescue" : record_.rescue_reason);
        }
        return Status{};
    }
    return swap(target);
}

Status Supervisor::unshun(const std::string& build_id) {
    for (auto it = record_.shun.begin(); it != record_.shun.end(); ++it) {
        if (it->id == build_id) {
            record_.shun.erase(it);
            return save_record_durable();
        }
    }
    return refuse(Code::not_found, "unshun " + build_id + ": not on shun list");
}

Status Supervisor::enter_rescue(const std::string& reason) {
    transition_rescue(record_.last_good, reason.empty() ? "operator opened rescue view" : reason);
    return Status{};
}

void Supervisor::fail_checking_candidate(const std::string& reason, Step obs_step, std::int64_t now) {
    const std::string failed_id = cand_id_;
    if (cand_pair_ != 0) {
        (void)peer_.stop_pair(cand_pair_);  // best-effort teardown of failed candidate
        held_.revoke(cand_pair_);
        cand_pair_ = 0;
    }
    add_shun(failed_id, reason, now);
    record_.probation.clear();
    cand_id_.clear();
    cand_handover_.clear();
    cand_pending_surface_ = 0;
    cand_has_new_surface_ = false;
    if (lg_pair_ != 0) {
        if (Status s = save_record_durable(); !s.ok()) {
            transition_rescue(failed_id, "failed to persist candidate rollback: " + s.what);
        } else {
            phase_ = Phase::running;
        }
    } else {
        transition_rescue(failed_id, reason);
    }
    emit(obs_step, failed_id, false, reason);
}

void Supervisor::fail_restart_last_good(const std::string& reason, std::int64_t now) {
    const std::string failed_lg = record_.last_good;
    if (lg_pair_ != 0) {
        (void)peer_.stop_pair(lg_pair_);  // best-effort teardown of failed restart
        held_.revoke(lg_pair_);
        lg_pair_ = 0;
    }
    active_pair_ = 0;
    restart_ready_to_present_ = false;
    record_lg_crash(now);
    const bool to_rescue = crash_loop_reached(now);
    if (to_rescue) {
        advance_good_ring_or_rescue(failed_lg, reason, now);
    } else {
        begin_restart_last_good("retry restart of last_good", now);
    }
    emit(Step::lg_restart_fail, failed_lg, !to_rescue, reason);
}

bool Supervisor::handle_check_event(const AppEvent& ev, CheckState& st, bool is_candidate, std::int64_t now,
                                    Step& fail_step, std::string& fail_reason) {
    switch (ev.kind) {
        case AppEvent::Kind::exited:
            fail_step = Step::cand_crash_check;
            fail_reason = std::string(role_name(ev.role)) + " exited during check (" + format_exit(ev.exit_status) + ")";
            return false;
        case AppEvent::Kind::hello:
            if (!options_.core_version.accepts(ev.version)) {
                fail_step = Step::cand_hello;
                fail_reason = std::string("incompatible Core.schema version from ") + role_name(ev.role) + ": core " +
                              options_.core_version.str() + ", app needs " + ev.version.req_str();
                return false;
            }
            if (ev.min_readable_state_epoch > ev.current_state_epoch) {
                fail_step = Step::cand_hello;
                fail_reason = std::string("inverted state_epoch in hello from ") + role_name(ev.role);
                return false;
            }
            if (ev.role == AppRole::server) st.server_hello = true;
            if (ev.role == AppRole::window) st.window_hello = true;
            if (st.server_hello && st.window_hello && !st.emitted_hello) {
                st.emitted_hello = true;
                if (is_candidate) emit(Step::cand_hello, cand_id_, true);
            }
            return true;
        case AppEvent::Kind::self_check_passed:
            st.self_check_ok = true;
            if (is_candidate && !st.emitted_self_check) {
                st.emitted_self_check = true;
                emit(Step::cand_self_check, cand_id_, true);
            }
            return true;
        case AppEvent::Kind::self_check_failed:
            fail_step = Step::cand_self_check;
            fail_reason = "self-check failed: " + (ev.detail.empty() ? "unspecified" : ev.detail);
            return false;
        case AppEvent::Kind::ready:
            if (ev.role == AppRole::server) st.server_ready = true;
            if (ev.role == AppRole::window) st.window_ready = true;
            if (st.server_ready && st.window_ready && !st.emitted_ready) {
                st.emitted_ready = true;
                if (is_candidate) emit(Step::cand_ready, cand_id_, true);
            }
            return true;
        case AppEvent::Kind::surface_frame:
            if (ev.surface_handle != 0) {
                st.surface_handle = ev.surface_handle;
                st.frame_number = ev.frame_number;
                st.has_surface = true;
                if (is_candidate && !st.emitted_surface) {
                    st.emitted_surface = true;
                    emit(Step::cand_surface, cand_id_, true);
                }
            }
            return true;
        case AppEvent::Kind::heartbeat:
            if (is_candidate) {
                if (ev.role == AppRole::server) cand_srv_hb_ms_ = now;
                else cand_win_hb_ms_ = now;
            } else {
                if (ev.role == AppRole::server) lg_srv_hb_ms_ = now;
                else lg_win_hb_ms_ = now;
            }
            return true;
        case AppEvent::Kind::handover:
            if (!ev.bytes.empty()) {
                if (is_candidate) cand_handover_ = ev.bytes;
                else record_.handover = ev.bytes;
            }
            return true;
    }
    return true;
}

Status Supervisor::step() {
    const std::int64_t now = monotonic_now_ms();
    std::vector<AppEvent> events;
    peer_.poll_events(events);

    if (phase_ == Phase::checking || phase_ == Phase::ready_to_switch || phase_ == Phase::probation ||
        phase_ == Phase::rollback_pending) {
        for (const AppEvent& ev : events) {
            if (lg_pair_ == 0 || ev.pair != lg_pair_) continue;
            if (ev.kind == AppEvent::Kind::exited) {
                (void)peer_.stop_pair(lg_pair_);  // best-effort teardown after idle exit
                held_.revoke(lg_pair_);
                lg_pair_ = 0;
                lg_idle_ = false;
                if (active_pair_ != cand_pair_) active_pair_ = 0;
                emit(Step::lg_idle_crash, record_.last_good);
            } else if (ev.kind == AppEvent::Kind::heartbeat) {
                if (ev.role == AppRole::server) lg_srv_hb_ms_ = now;
                else lg_win_hb_ms_ = now;
            } else if (ev.kind == AppEvent::Kind::surface_frame && ev.surface_handle != 0 && phase_ != Phase::probation) {
                lg_pending_surface_ = ev.surface_handle;
                lg_has_new_surface_ = true;
            } else if (ev.kind == AppEvent::Kind::handover && phase_ != Phase::probation && !ev.bytes.empty()) {
                record_.handover = ev.bytes;
            }
        }
    }

    auto frame_fallback_due = [&]() {
        return options_.headless || (options_.max_frame_wait_ms > 0 && (now - frame_wait_since_ms_) >= options_.max_frame_wait_ms);
    };

    switch (phase_) {
        case Phase::stopped:
        case Phase::rescue:
            return Status{};

        case Phase::checking: {
            for (const AppEvent& ev : events) {
                if (ev.pair != cand_pair_) continue;
                Step fail_step = Step::cand_crash_check;
                std::string why;
                if (!handle_check_event(ev, check_, true, now, fail_step, why)) {
                    fail_checking_candidate(why, fail_step, now);
                    return Status{};
                }
            }
            if (check_.server_hello && check_.window_hello && check_.self_check_ok && check_.server_ready &&
                check_.window_ready && check_.has_surface) {
                phase_ = Phase::ready_to_switch;
                frame_wait_since_ms_ = now;
                cand_srv_hb_ms_ = now;
                cand_win_hb_ms_ = now;
                emit(Step::finish_check, cand_id_);
                if (options_.headless) perform_frame_switch(now);
                return Status{};
            }
            if (elapsed_at_least(now, check_.started_ms, options_.check_timeout_ms)) {
                std::string missing;
                if (!check_.server_hello || !check_.window_hello) missing += " hello";
                if (!check_.self_check_ok) missing += " self_check";
                if (!check_.server_ready || !check_.window_ready) missing += " ready";
                if (!check_.has_surface) missing += " surface";
                fail_checking_candidate("candidate timed out during startup check (missing:" + missing + ")",
                                        Step::check_timeout, now);
            }
            return Status{};
        }

        case Phase::ready_to_switch: {
            for (const AppEvent& ev : events) {
                if (ev.pair != cand_pair_) continue;
                if (ev.kind == AppEvent::Kind::exited) {
                    fail_checking_candidate("candidate exited before frame-boundary switch (" +
                                                format_exit(ev.exit_status) + ")",
                                            Step::cand_crash_before_switch, now);
                    return Status{};
                }
                if (ev.kind == AppEvent::Kind::self_check_failed) {
                    fail_checking_candidate("self-check failed before switch: " + ev.detail,
                                            Step::cand_self_check, now);
                    return Status{};
                }
                if (ev.kind == AppEvent::Kind::heartbeat) {
                    if (ev.role == AppRole::server) cand_srv_hb_ms_ = now;
                    else cand_win_hb_ms_ = now;
                } else if (ev.kind == AppEvent::Kind::surface_frame && ev.surface_handle != 0) {
                    check_.surface_handle = ev.surface_handle;
                } else if (ev.kind == AppEvent::Kind::handover && !ev.bytes.empty()) {
                    cand_handover_ = ev.bytes;
                }
            }
            if ((now - cand_srv_hb_ms_) >= options_.heartbeat_timeout_ms ||
                (now - cand_win_hb_ms_) >= options_.heartbeat_timeout_ms) {
                fail_checking_candidate("candidate heartbeat stalled waiting for frame switch",
                                        Step::cand_crash_before_switch, now);
                return Status{};
            }
            if (frame_fallback_due()) perform_frame_switch(now);
            return Status{};
        }

        case Phase::probation: {
            for (const AppEvent& ev : events) {
                if (ev.pair != cand_pair_) continue;
                if (ev.kind == AppEvent::Kind::exited) {
                    const std::string failed_id = cand_id_;
                    const std::string why = std::string(role_name(ev.role)) + " exited during probation (" +
                                            format_exit(ev.exit_status) + ")";
                    (void)peer_.stop_pair(cand_pair_);  // best-effort teardown after probation exit
                    held_.revoke(cand_pair_);
                    cand_pair_ = 0;
                    pending_fail_id_ = failed_id;
                    pending_fail_reason_ = why;
                    phase_ = Phase::rollback_pending;
                    frame_wait_since_ms_ = now;
                    emit(Step::cand_crash_probation, failed_id, false, why);
                    if (options_.headless) perform_frame_rollback(now);
                    return Status{};
                }
                if (ev.kind == AppEvent::Kind::self_check_failed) {
                    const std::string failed_id = cand_id_;
                    const std::string why = "self-check failed during probation: " + ev.detail;
                    (void)peer_.stop_pair(cand_pair_);  // best-effort teardown after probation failure
                    held_.revoke(cand_pair_);
                    cand_pair_ = 0;
                    pending_fail_id_ = failed_id;
                    pending_fail_reason_ = why;
                    phase_ = Phase::rollback_pending;
                    frame_wait_since_ms_ = now;
                    emit(Step::cand_crash_probation, failed_id, false, why);
                    if (options_.headless) perform_frame_rollback(now);
                    return Status{};
                }
                if (ev.kind == AppEvent::Kind::heartbeat) {
                    if (ev.role == AppRole::server) cand_srv_hb_ms_ = now;
                    else cand_win_hb_ms_ = now;
                } else if (ev.kind == AppEvent::Kind::surface_frame && ev.surface_handle != 0) {
                    cand_pending_surface_ = ev.surface_handle;
                    cand_has_new_surface_ = true;
                } else if (ev.kind == AppEvent::Kind::handover && !ev.bytes.empty()) {
                    cand_handover_ = ev.bytes;
                }
            }

            const bool srv_stalled = elapsed_at_least(now, cand_srv_hb_ms_, options_.heartbeat_timeout_ms);
            const bool win_stalled = elapsed_at_least(now, cand_win_hb_ms_, options_.heartbeat_timeout_ms);
            if (srv_stalled || win_stalled) {
                const std::string failed_id = cand_id_;
                const std::string who = (srv_stalled && win_stalled) ? "server+window"
                                        : (srv_stalled ? "server" : "window");
                const std::string why = who + " heartbeat stalled during probation";
                emit(Step::cand_hb_stall, failed_id, false, why);
                (void)peer_.stop_pair(cand_pair_);  // best-effort teardown after heartbeat stall
                held_.revoke(cand_pair_);
                cand_pair_ = 0;
                pending_fail_id_ = failed_id;
                pending_fail_reason_ = why;
                phase_ = Phase::rollback_pending;
                frame_wait_since_ms_ = now;
                emit(Step::probation_hb_timeout, failed_id, false, why);
                if (options_.headless) perform_frame_rollback(now);
                return Status{};
            }

            if ((now - probation_started_ms_) >= options_.probation_ms) {
                emit(Step::probation_advance, cand_id_);
                SupervisorRecord saved = record_;
                SupervisorRecord promoted = record_;
                promoted.last_good = cand_id_;
                for (auto it = promoted.good_ring.begin(); it != promoted.good_ring.end();) {
                    if (*it == cand_id_) it = promoted.good_ring.erase(it); else ++it;
                }
                promoted.good_ring.insert(promoted.good_ring.begin(), cand_id_);
                if (promoted.good_ring.size() > kMaxGoodRing) promoted.good_ring.resize(kMaxGoodRing);
                promoted.probation.clear();
                promoted.rescue_build.clear();
                promoted.rescue_reason.clear();
                promoted.held_ids = held_.list_held();
                if (!cand_handover_.empty()) promoted.handover = cand_handover_;
                record_ = promoted;
                Status s = save_record_durable();
                if (!s.ok()) {
                    record_ = std::move(saved);
                    return s;
                }

                const PairId old_lg = lg_pair_;
                if (old_lg != 0) {
                    (void)peer_.stop_pair(old_lg);  // best-effort teardown of superseded last_good
                    held_.revoke(old_lg);
                }
                lg_pair_ = cand_pair_;
                cand_pair_ = 0;
                lg_surface_ = cand_pending_surface_ != 0 ? cand_pending_surface_ : check_.surface_handle;
                presented_surface_ = lg_surface_;
                active_pair_ = lg_pair_;
                lg_idle_ = false;
                cand_id_.clear();
                cand_handover_.clear();
                cand_pending_surface_ = 0;
                cand_has_new_surface_ = false;
                lg_pending_surface_ = 0;
                lg_has_new_surface_ = false;
                lg_srv_hb_ms_ = now;
                lg_win_hb_ms_ = now;
                lg_crash_times_.clear();
                phase_ = Phase::running;
                emit(Step::promote, record_.last_good);
            }
            return Status{};
        }

        case Phase::rollback_pending:
            if (frame_fallback_due()) perform_frame_rollback(now);
            return Status{};

        case Phase::running: {
            bool lg_died = false;
            std::string death_why;
            for (const AppEvent& ev : events) {
                if (ev.pair != lg_pair_) continue;
                if (ev.kind == AppEvent::Kind::exited) {
                    lg_died = true;
                    death_why = std::string(role_name(ev.role)) + " exited (" + format_exit(ev.exit_status) + ")";
                    break;
                }
                if (ev.kind == AppEvent::Kind::heartbeat) {
                    if (ev.role == AppRole::server) lg_srv_hb_ms_ = now;
                    else lg_win_hb_ms_ = now;
                } else if (ev.kind == AppEvent::Kind::surface_frame && ev.surface_handle != 0) {
                    lg_pending_surface_ = ev.surface_handle;
                    lg_has_new_surface_ = true;
                } else if (ev.kind == AppEvent::Kind::handover && !ev.bytes.empty()) {
                    record_.handover = ev.bytes;
                }
            }
            if (!lg_died && options_.monitor_running_heartbeats && lg_pair_ != 0) {
                if (elapsed_at_least(now, lg_srv_hb_ms_, options_.heartbeat_timeout_ms)) {
                    lg_died = true;
                    death_why = "last_good server heartbeat stalled";
                } else if (elapsed_at_least(now, lg_win_hb_ms_, options_.heartbeat_timeout_ms)) {
                    lg_died = true;
                    death_why = "last_good window heartbeat stalled";
                }
            }
            if (lg_died && lg_pair_ != 0) {
                const std::string failed_lg = record_.last_good;
                (void)peer_.stop_pair(lg_pair_);  // best-effort teardown after last_good death
                held_.revoke(lg_pair_);
                lg_pair_ = 0;
                active_pair_ = 0;
                record_lg_crash(now);
                const bool to_rescue = crash_loop_reached(now);
                if (to_rescue) {
                    advance_good_ring_or_rescue(failed_lg, death_why, now);
                } else {
                    begin_restart_last_good(death_why, now);
                }
                emit(Step::lg_crash, failed_lg, !to_rescue, death_why);
            }
            return Status{};
        }

        case Phase::restarting_last_good: {
            if (restart_ready_to_present_) {
                for (const AppEvent& ev : events) {
                    if (ev.pair != lg_pair_) continue;
                    if (ev.kind == AppEvent::Kind::exited) {
                        fail_restart_last_good("last_good exited before frame switch (" + format_exit(ev.exit_status) + ")", now);
                        return Status{};
                    }
                    if (ev.kind == AppEvent::Kind::heartbeat) {
                        if (ev.role == AppRole::server) lg_srv_hb_ms_ = now;
                        else lg_win_hb_ms_ = now;
                    }
                }
                if (frame_fallback_due()) perform_restart_present(now);
                return Status{};
            }
            for (const AppEvent& ev : events) {
                if (ev.pair != lg_pair_) continue;
                Step fail_step = Step::lg_restart_fail;
                std::string why;
                if (!handle_check_event(ev, check_, false, now, fail_step, why)) {
                    fail_restart_last_good(why, now);
                    return Status{};
                }
            }
            if (check_.server_hello && check_.window_hello && check_.self_check_ok && check_.server_ready &&
                check_.window_ready && check_.has_surface) {
                restart_ready_to_present_ = true;
                frame_wait_since_ms_ = now;
                emit(Step::lg_restart_ready, record_.last_good);
                if (options_.headless) perform_restart_present(now);
                return Status{};
            }
            if (elapsed_at_least(now, check_.started_ms, options_.check_timeout_ms)) {
                fail_restart_last_good("last_good timed out during startup check", now);
            }
            return Status{};
        }
    }
    return Status{};
}

void Supervisor::perform_frame_switch(std::int64_t now) {
    if (Status s = held_.activate(cand_pair_); !s.ok()) {
        fail_checking_candidate("failed to activate held processes: " + s.what, Step::cand_crash_before_switch, now);
        return;
    }
    cand_pending_surface_ = check_.surface_handle;
    peer_.switch_presentation(cand_pair_, cand_pending_surface_, ++record_.next_frame_seq);
    presented_surface_ = cand_pending_surface_;
    cand_has_new_surface_ = false;
    if (lg_pair_ != 0) {
        peer_.set_idle(lg_pair_, true);
        lg_idle_ = true;
    }
    active_pair_ = cand_pair_;
    cand_srv_hb_ms_ = now;
    cand_win_hb_ms_ = now;
    probation_started_ms_ = now;
    phase_ = Phase::probation;
    if (fault_early_promote_) {
        push_good_ring(cand_id_);
        record_.probation.clear();
        (void)save_record_durable();
    }
    emit(Step::frame_switch, cand_id_);
    peer_.send_frame_tick(cand_pair_, record_.next_frame_seq);
}

void Supervisor::perform_frame_rollback(std::int64_t now) {
    const std::string failed_id = pending_fail_id_;
    const std::string failed_why = pending_fail_reason_;
    if (!failed_id.empty()) add_shun(failed_id, failed_why, now);
    record_.probation.clear();
    cand_id_.clear();
    cand_handover_.clear();
    cand_pending_surface_ = 0;
    cand_has_new_surface_ = false;
    pending_fail_id_.clear();
    pending_fail_reason_.clear();

    if (lg_pair_ != 0) {
        Status rs = save_record_durable();
        if (rs.ok()) {
            peer_.set_idle(lg_pair_, false);
            lg_idle_ = false;
            rs = held_.activate(lg_pair_);
        }
        if (!rs.ok()) {
            active_pair_ = 0;
            transition_rescue(failed_id, "warm rollback failed: " + rs.what);
            emit(Step::frame_rollback, record_.last_good);
            return;
        }
        peer_.switch_presentation(lg_pair_, lg_surface_, ++record_.next_frame_seq);
        presented_surface_ = lg_surface_;
        active_pair_ = lg_pair_;
        lg_srv_hb_ms_ = now;
        lg_win_hb_ms_ = now;
        phase_ = Phase::running;
        emit(Step::frame_rollback, record_.last_good);
        peer_.send_frame_tick(lg_pair_, record_.next_frame_seq);
    } else if (!swap_from_running_ || record_.last_good.empty()) {
        active_pair_ = 0;
        transition_rescue(failed_id, failed_why);
        emit(Step::frame_rollback, record_.last_good);
    } else {
        const std::string failed_lg = record_.last_good;
        active_pair_ = 0;
        record_lg_crash(now);
        if (crash_loop_reached(now)) {
            advance_good_ring_or_rescue(failed_lg, "last_good died while idle and crash-looped", now);
        } else {
            (void)save_record_durable();
            begin_restart_last_good("last_good died while idle during probation", now);
        }
        emit(Step::frame_rollback, record_.last_good);
    }
}

void Supervisor::perform_restart_present(std::int64_t now) {
    if (!restart_ready_to_present_ || lg_pair_ == 0) return;
    if (Status s = held_.activate(lg_pair_); !s.ok()) {
        fail_restart_last_good("failed to activate held processes: " + s.what, now);
        return;
    }
    lg_surface_ = check_.surface_handle;
    peer_.switch_presentation(lg_pair_, lg_surface_, ++record_.next_frame_seq);
    presented_surface_ = lg_surface_;
    active_pair_ = lg_pair_;
    lg_idle_ = false;
    lg_srv_hb_ms_ = now;
    lg_win_hb_ms_ = now;
    restart_ready_to_present_ = false;
    phase_ = Phase::running;
    emit(Step::lg_restart_present, record_.last_good);
}

void Supervisor::on_frame_tick() {
    const std::int64_t now = monotonic_now_ms();
    switch (phase_) {
        case Phase::stopped:
        case Phase::rescue:
            return;

        case Phase::ready_to_switch:
            perform_frame_switch(now);
            return;

        case Phase::rollback_pending:
            perform_frame_rollback(now);
            return;

        case Phase::restarting_last_good:
            perform_restart_present(now);
            if (lg_pair_ != 0) peer_.send_frame_tick(lg_pair_, record_.next_frame_seq);
            return;

        case Phase::checking:
            if (lg_pair_ != 0) {
                if (lg_has_new_surface_ && lg_pending_surface_ != 0) {
                    lg_surface_ = lg_pending_surface_;
                    peer_.switch_presentation(lg_pair_, lg_surface_, ++record_.next_frame_seq);
                    presented_surface_ = lg_surface_;
                    lg_has_new_surface_ = false;
                }
                peer_.send_frame_tick(lg_pair_, record_.next_frame_seq);
            }
            if (cand_pair_ != 0) peer_.send_frame_tick(cand_pair_, record_.next_frame_seq + 1);
            return;

        case Phase::probation:
            if (cand_pair_ != 0) {
                if (cand_has_new_surface_ && cand_pending_surface_ != 0) {
                    peer_.switch_presentation(cand_pair_, cand_pending_surface_, ++record_.next_frame_seq);
                    presented_surface_ = cand_pending_surface_;
                    cand_has_new_surface_ = false;
                }
                peer_.send_frame_tick(cand_pair_, record_.next_frame_seq);
            }
            return;

        case Phase::running:
            if (lg_pair_ != 0) {
                if (lg_has_new_surface_ && lg_pending_surface_ != 0) {
                    lg_surface_ = lg_pending_surface_;
                    peer_.switch_presentation(lg_pair_, lg_surface_, ++record_.next_frame_seq);
                    presented_surface_ = lg_surface_;
                    lg_pending_surface_ = 0;
                    lg_has_new_surface_ = false;
                }
                peer_.send_frame_tick(lg_pair_, record_.next_frame_seq);
            }
            return;
    }
}

StatusSnapshot Supervisor::snapshot() const {
    StatusSnapshot s;
    s.phase = phase_;
    s.last_good = record_.last_good;
    s.good_ring = record_.good_ring;
    s.candidate = cand_id_;
    s.rescue_build = record_.rescue_build;
    s.rescue_reason = record_.rescue_reason;
    if (phase_ == Phase::probation || phase_ == Phase::rollback_pending) {
        s.active_slot = ActiveSlot::candidate;
    } else if (active_pair_ != 0 && active_pair_ == lg_pair_) {
        s.active_slot = ActiveSlot::last_good;
    } else {
        s.active_slot = ActiveSlot::none;
    }
    s.active_pair = active_pair_;
    s.last_good_pair = lg_pair_;
    s.candidate_pair = cand_pair_;
    s.presented_surface = presented_surface_;
    s.next_frame_seq = record_.next_frame_seq;
    s.last_good_idle = lg_idle_;
    s.shun_count = record_.shun.size();
    s.lg_crashes_in_window = lg_crash_times_.size();
    s.handover = record_.handover;
    return s;
}

}  // namespace nexus::core::supervisor
