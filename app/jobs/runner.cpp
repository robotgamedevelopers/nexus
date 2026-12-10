#include "jobs/jobs.h"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace nexus::app::jobs {

const char* ended_outcome_name(EndedOutcome outcome) {
    switch (outcome) {
        case EndedOutcome::ended: return "ended";
        case EndedOutcome::finished_on_own: return "finished on its own";
        case EndedOutcome::asked_unknown: return "asked, outcome unknown";
        case EndedOutcome::left_running: return "still running, left by nexus";
        case EndedOutcome::driver_unknown: return "unknown";
    }
    return "unknown";
}

const char* job_state_name(JobState state) {
    switch (state) {
        case JobState::running: return "running";
        case JobState::exited: return "exited";
        case JobState::cancelled: return "cancelled";
        case JobState::lost: return "lost";
    }
    return "unknown";
}

// ---- LogRing ----

void LogRing::append(const std::string& chunk) {
    if (chunk.empty()) return;
    total_ += chunk.size();
    if (capacity_ == 0) {
        dropped_ += chunk.size();
        return;
    }
    if (chunk.size() >= capacity_) {
        const std::size_t keep = capacity_;
        dropped_ += data_.size() + (chunk.size() - keep);
        data_ = chunk.substr(chunk.size() - keep, keep);
        return;
    }
    if (data_.size() + chunk.size() > capacity_) {
        const std::size_t drop = (data_.size() + chunk.size()) - capacity_;
        dropped_ += drop;
        data_.erase(0, drop);
    }
    data_.append(chunk);
}

// ---- MemoryEndedWorkStore ----

Status MemoryEndedWorkStore::load_all(std::vector<EndedSessionState>& out) {
    out = states_;
    return Status{};
}

Status MemoryEndedWorkStore::upsert(const EndedSessionState& state) {
    for (EndedSessionState& s : states_) {
        if (s.session_id == state.session_id) {
            s = state;
            return Status{};
        }
    }
    states_.push_back(state);
    return Status{};
}

// ---- EndedWorkTracker ----

EndedWorkTracker::EndedWorkTracker(Clock& clock, AuditLog& audit, EndedWorkStore* store)
    : clock_(clock), audit_(audit), store_(store != nullptr ? store : &fallback_store_) {}

Status EndedWorkTracker::load() { return store_->load_all(sessions_); }

EndedSessionState* EndedWorkTracker::find(const std::string& session_id) {
    for (EndedSessionState& s : sessions_) if (s.session_id == session_id) return &s;
    return nullptr;
}

const EndedSessionState* EndedWorkTracker::find(const std::string& session_id) const {
    for (const EndedSessionState& s : sessions_) if (s.session_id == session_id) return &s;
    return nullptr;
}

EndedSessionState& EndedWorkTracker::get_or_create(const std::string& session_id) {
    if (EndedSessionState* s = find(session_id)) return *s;
    EndedSessionState created;
    created.session_id = session_id;
    sessions_.push_back(std::move(created));
    return sessions_.back();
}

Status EndedWorkTracker::persist(const EndedSessionState& st) { return store_->upsert(st); }

namespace {

void push_capped(std::vector<EndedWorkLine>& dst, std::size_t& overflow, const EndedWorkLine& line) {
    if (dst.size() < kMaxEndedWorkLines) {
        dst.push_back(line);
    } else {
        dst.erase(dst.begin());
        dst.push_back(line);
        ++overflow;
    }
}

void promote_later(EndedSessionState& st) {
    for (const EndedWorkLine& l : st.later_updates) {
        push_capped(st.updates, st.overflow_count, l);
    }
    st.later_updates.clear();
}

std::string format_line(const EndedWorkLine& l) {
    std::ostringstream o;
    o << "- " << l.label;
    if (l.pid > 0) o << " (pid " << l.pid << ")";
    o << ": ";
    switch (l.outcome) {
        case EndedOutcome::ended:
            o << "nexus asked it to stop at " << l.at_unix << ", and it was gone";
            if (l.verified_at_unix > 0) o << " at " << l.verified_at_unix;
            break;
        case EndedOutcome::finished_on_own:
            o << "finished on its own before " << l.at_unix;
            break;
        case EndedOutcome::asked_unknown:
            o << "nexus asked it to stop at " << l.at_unix << "; outcome unknown";
            break;
        case EndedOutcome::left_running:
            o << "still running at " << l.at_unix << ", left running by nexus";
            break;
        case EndedOutcome::driver_unknown:
            o << "your previous driver, and the background programs and sub-agents it ran: unknown";
            break;
    }
    if (!l.detail.empty()) o << " (" << l.detail << ")";
    if (l.is_update) o << " (an update: newer evidence than an earlier notice gave)";
    return o.str();
}

}  // namespace

Status EndedWorkTracker::start_session(const std::string& session_id) {
    if (session_id.empty()) return Status{Code::invalid, 0, "ended-work: empty session_id"};
    EndedSessionState& st = get_or_create(session_id);
    if (st.live) return Status{};
    st.live = true;
    return persist(st);
}

Status EndedWorkTracker::note_session_ended(const std::string& session_id, const std::vector<EndedWorkLine>& lines) {
    if (session_id.empty()) return Status{Code::invalid, 0, "ended-work: empty session_id"};
    EndedSessionState& st = get_or_create(session_id);
    st.live = false;
    for (const EndedWorkLine& l : lines) push_capped(st.pending_lines, st.overflow_count, l);
    if (st.carried_notice_id != 0) {
        st.repeated = true;
        st.carried_notice_id = 0;
    }
    st.arrived = false;
    promote_later(st);
    return persist(st);
}

Status EndedWorkTracker::restore_after_restart() {
    return adopt_across_swap({});
}

Status EndedWorkTracker::adopt_across_swap(const std::set<std::string>& adopted_live_sessions) {
    const std::int64_t now = clock_.now_seconds();
    for (EndedSessionState& st : sessions_) {
        if (adopted_live_sessions.count(st.session_id) > 0) {
            if (!st.live) {
                st.live = true;
                Status s = persist(st);
                if (!s.ok()) return s;
            }
            continue;
        }
        bool changed = false;
        if (st.live) {
            st.live = false;
            EndedWorkLine unknown;
            unknown.label = "previous driver";
            unknown.outcome = EndedOutcome::driver_unknown;
            unknown.at_unix = now;
            push_capped(st.pending_lines, st.overflow_count, unknown);
            changed = true;
        }
        if (st.carried_notice_id != 0) {
            st.repeated = true;
            st.carried_notice_id = 0;
            changed = true;
        }
        if (!st.later_updates.empty()) {
            promote_later(st);
            changed = true;
        }
        if (st.arrived) {
            st.arrived = false;
            changed = true;
        }
        if (changed) {
            Status s = persist(st);
            if (!s.ok()) return s;
        }
    }
    return audit_.record(AuditKind::engine_restart, "engine", "ended_work", "ok");
}

Status EndedWorkTracker::record_newer_evidence(const std::string& session_id, EndedWorkLine update) {
    if (session_id.empty()) return Status{Code::invalid, 0, "ended-work: empty session_id"};
    EndedSessionState& st = get_or_create(session_id);
    update.is_update = true;
    if (st.carried_notice_id != 0) {
        push_capped(st.later_updates, st.overflow_count, update);
    } else {
        push_capped(st.updates, st.overflow_count, update);
    }
    return persist(st);
}

Status EndedWorkTracker::write_notice(const std::string& session_id, std::uint64_t& out_notice_id,
                                      std::string& out_block, bool& out_has_notice) {
    out_notice_id = 0;
    out_block.clear();
    out_has_notice = false;
    EndedSessionState* st = find(session_id);
    if (st == nullptr || (st->pending_lines.empty() && st->updates.empty())) return Status{};

    if (st->active_notice_id == 0) st->active_notice_id = st->next_notice_seq++;
    st->carried_notice_id = st->active_notice_id;
    st->arrived = false;
    out_notice_id = st->carried_notice_id;
    out_has_notice = true;

    std::ostringstream oss;
    oss << "[nexus: notice ended-work-" << out_notice_id
        << ", what became of your previous driver's background work. nexus started none of it again for you, and "
           "reading this starts nothing";
    if (st->repeated) oss << "; possibly repeated (nexus restarted before it was confirmed)";
    oss << "]\n";
    for (const EndedWorkLine& l : st->pending_lines) oss << format_line(l) << "\n";
    for (const EndedWorkLine& u : st->updates) oss << format_line(u) << "\n";
    if (st->overflow_count > 0) {
        oss << "(" << st->overflow_count << " older ended-work lines omitted; see server audit log)\n";
    }
    out_block = oss.str();

    Status s = persist(*st);
    if (!s.ok()) return s;
    return audit_.record(AuditKind::ended_notice, session_id, "ended-work-" + std::to_string(out_notice_id), "written");
}

Status EndedWorkTracker::mark_pipe_arrived(const std::string& session_id) {
    EndedSessionState* st = find(session_id);
    if (st == nullptr || st->carried_notice_id == 0) {
        return Status{Code::closed, 0, "ended-work pipe: no carried notice"};
    }
    st->arrived = true;
    return persist(*st);
}

Status EndedWorkTracker::confirm_notice(const std::string& session_id, std::uint64_t notice_id) {
    EndedSessionState* st = find(session_id);
    if (st == nullptr || st->carried_notice_id == 0 || st->carried_notice_id != notice_id) {
        return Status{Code::invalid, 0, "ended-work confirm: notice id does not match carried notice"};
    }
    if (!st->arrived) {
        return Status{Code::closed, 0, "ended-work confirm: notice has not arrived at driver yet"};
    }
    st->pending_lines.clear();
    st->updates.clear();
    st->overflow_count = 0;
    st->carried_notice_id = 0;
    st->active_notice_id = 0;
    st->arrived = false;
    st->repeated = false;
    promote_later(*st);
    Status s = persist(*st);
    if (!s.ok()) return s;
    return audit_.record(AuditKind::ended_notice, session_id, "ended-work-" + std::to_string(notice_id), "confirmed");
}

bool EndedWorkTracker::inspect(const std::string& session_id, EndedSessionState& out) const {
    const EndedSessionState* st = find(session_id);
    if (st == nullptr) return false;
    out = *st;
    return true;
}

// ---- MemoryJobStore ----

Status MemoryJobStore::load(std::uint64_t& next_id, std::vector<JobRecord>& records) {
    next_id = next_id_;
    records = records_;
    return Status{};
}

Status MemoryJobStore::save_next_id(std::uint64_t next_id) {
    next_id_ = next_id;
    return Status{};
}

Status MemoryJobStore::upsert(const JobRecord& record) {
    for (JobRecord& r : records_) {
        if (r.id == record.id) { r = record; return Status{}; }
    }
    records_.push_back(record);
    return Status{};
}

// ---- JobManager ----

JobManager::JobManager(core::held::Manager& held, Clock& clock, AuditLog& audit, JobStore* store,
                       CapabilityChecker* caps, WallEnforcer* wall, EndedWorkTracker* ended_work,
                       const vault::Redactor* redactor)
    : held_(held), clock_(clock), audit_(audit), store_(store != nullptr ? store : &fallback_store_),
      caps_(caps), wall_(wall), ended_work_(ended_work), redactor_(redactor) {}

JobManager::~JobManager() {
    for (Entry& e : entries_) {
        flush_redactor(e);
    }
}

std::vector<OutputChannel> output_channels(const std::vector<std::string>& channel_names) {
    std::vector<OutputChannel> out;
    for (std::size_t i = 0; i < channel_names.size(); ++i) {
        if (channel_names[i] == kStdoutChannel) {
            out.push_back({i, 1});
        } else if (channel_names[i] == kStderrChannel) {
            out.push_back({i, 2});
        }
    }
    return out;
}

bool engine_keeps_channel(std::string_view channel_name) {
    return channel_name != kWallPlanChannel;
}

bool drain_outputs(const std::vector<OutputChannel>& outputs, bool final_drain, const DrainBudget& budget,
                   std::size_t& bytes_drained, const DrainRead& read, const DrainSink& sink) {
    std::vector<bool> open(outputs.size(), true);
    char buf[4096];
    std::size_t call_read = 0;
    bool truncated = false;
    bool progressed = true;
    while (progressed && call_read < budget.call_limit) {
        progressed = false;
        for (std::size_t k = 0; k < outputs.size(); ++k) {
            if (!open[k] || call_read >= budget.call_limit) {
                continue;
            }
            const std::size_t to_read = std::min<std::size_t>(sizeof buf, budget.call_limit - call_read);
            std::size_t got = 0;
            const Status s = read(outputs[k].index, buf, to_read, got);
            if (s.ok() && got > 0) {
                call_read += got;
                progressed = true;
                const std::size_t keep = bytes_drained < budget.max_bytes
                                             ? std::min<std::size_t>(got, budget.max_bytes - bytes_drained)
                                             : 0;
                if (keep > 0) {
                    bytes_drained += keep;
                    sink(outputs[k].stream, buf, keep);
                }
                if (keep < got) {
                    truncated = true;
                }
            } else if (s.ok() && got == 0) {
                open[k] = false;
            } else if (s.code != Code::busy) {
                open[k] = false;
            }
        }
    }
    if (final_drain && !truncated) {
        for (std::size_t k = 0; k < outputs.size(); ++k) {
            if (!open[k]) {
                continue;
            }
            char probe = 0;
            std::size_t pgot = 0;
            const Status ps = read(outputs[k].index, &probe, 1, pgot);
            if ((ps.ok() && pgot > 0) || ps.code == Code::busy) {
                truncated = true;
                break;
            }
        }
    }
    return truncated;
}

const vault::Redactor& JobManager::active_redactor() const {
    return redactor_ != nullptr ? *redactor_ : default_redactor_;
}

void JobManager::write_redacted_bytes(Entry& e, const std::string& bytes, std::size_t stream) {
    if (bytes.empty()) return;
    const std::size_t slot = stream < e.stream_redactors.size() ? stream : 0;
    if (!e.stream_redactors[slot]) {
        e.stream_redactors[slot] = std::make_unique<vault::StreamRedactor>(active_redactor());
    }
    const std::string scrubbed = e.stream_redactors[slot]->feed(bytes);
    if (scrubbed.empty()) return;
    e.ring.append(scrubbed);
    if (!e.record.log_file_path.empty()) {
        std::ofstream out(e.record.log_file_path, std::ios::app | std::ios::binary);
        out.write(scrubbed.data(), static_cast<std::streamsize>(scrubbed.size()));
    }
}

void JobManager::flush_redactor(Entry& e) {
    for (auto& sr : e.stream_redactors) {
        if (!sr) continue;
        const std::string tail = sr->finish();
        if (tail.empty()) continue;
        e.ring.append(tail);
        if (!e.record.log_file_path.empty()) {
            std::ofstream out(e.record.log_file_path, std::ios::app | std::ios::binary);
            out.write(tail.data(), static_cast<std::streamsize>(tail.size()));
        }
    }
}

JobManager::Entry* JobManager::find(std::uint64_t id) {
    for (Entry& e : entries_) if (e.record.id == id) return &e;
    return nullptr;
}

const JobManager::Entry* JobManager::find(std::uint64_t id) const {
    for (const Entry& e : entries_) if (e.record.id == id) return &e;
    return nullptr;
}

Status JobManager::lend_into(Entry& e) {
    Handle a, b;
    Status s = core::platform::local_pair(a, b);
    if (!s.ok()) return s;
    core::held::LendResult lr;
    if (!(s = held_.lend(e.record.held_id, a, lr)).ok()) return s;
    e.lent_handles.clear();
    e.lent_names.clear();
    e.outputs.clear();
    for (std::size_t i = 0; i < lr.handles_sent; ++i) {
        Handle rec;
        if (!(s = core::platform::recv_handle(b, rec)).ok()) return s;
        std::string name = i < lr.info.channels.size() ? lr.info.channels[i].name : std::string();
        if (!engine_keeps_channel(name)) {
            rec = Handle{};  // the child shares this open file description: the engine's copy is never read
        }
        e.lent_handles.push_back(std::move(rec));
        e.lent_names.push_back(std::move(name));
    }
    e.outputs = output_channels(e.lent_names);
    if (lr.info.record.state == core::held::State::exited && e.record.state == JobState::running) {
        e.record.state = JobState::exited;
        e.record.has_exit_status = lr.info.record.has_exit_status;
        e.record.exit_status = lr.info.record.exit_status;
        e.record.ended_unix = clock_.now_seconds();
    }
    return Status{};
}

void JobManager::drain_handles(Entry& e, bool final_drain) {
    // Only the outputs chosen by channel name (stdout, stderr) are read: never stdin, never the wall plan (whose
    // engine copy lend_into closed), never a channel by its position. Non-blocking round-robin reads so neither an
    // open pipe (e.g. inherited by a grandchild) nor a full pipe buffer can deadlock the child or hang the engine.
    // Bytes past max_drain_bytes are discarded while marking log_truncated so the child can finish its write().
    const std::size_t max_bytes = e.max_drain_bytes > 0 ? e.max_drain_bytes : (16u * 1024u * 1024u);
    DrainBudget budget;
    budget.max_bytes = max_bytes;
    budget.call_limit = final_drain ? max_bytes : (64u * 1024u);
    const bool truncated = drain_outputs(
        e.outputs, final_drain, budget, e.bytes_drained,
        [&e](std::size_t index, char* buf, std::size_t cap, std::size_t& got) -> Status {
            got = 0;
            if (index >= e.lent_handles.size() || !e.lent_handles[index].valid()) {
                return Status{Code::closed, 0, "job drain: output not lent"};
            }
            return core::platform::read_some_timeout(e.lent_handles[index], buf, cap, 0, got);
        },
        [this, &e](std::size_t stream, const char* bytes, std::size_t n) {
            write_redacted_bytes(e, std::string(bytes, n), stream);
        });
    if (truncated && !e.record.log_truncated) {
        e.record.log_truncated = true;
        const std::string marker = "\n[nexus: log truncated]\n";
        e.ring.append(marker);
        if (!e.record.log_file_path.empty()) {
            std::ofstream out(e.record.log_file_path, std::ios::app | std::ios::binary);
            out.write(marker.data(), static_cast<std::streamsize>(marker.size()));
        }
        (void)audit_.record(AuditKind::job_exit, e.record.principal, "job-" + std::to_string(e.record.id),
                            "log_truncated", "cap=" + std::to_string(max_bytes));
    }
}

void JobManager::record_end_line(const Entry& e, EndedOutcome outcome) {
    if (ended_work_ == nullptr || e.record.session_id.empty()) return;
    EndedWorkLine line;
    line.label = e.record.name.empty() ? ("job-" + std::to_string(e.record.id)) : e.record.name;
    line.pid = e.record.pid;
    line.outcome = outcome;
    line.at_unix = e.record.ended_unix > 0 ? e.record.ended_unix : clock_.now_seconds();
    line.verified_at_unix = line.outcome == EndedOutcome::ended ? line.at_unix : 0;
    (void)ended_work_->note_session_ended(e.record.session_id, {line});
}

Status JobManager::submit(const JobSpec& spec, JobRecord& out) {
    if (spec.argv.empty() || spec.argv[0].empty()) {
        return Status{Code::invalid, 0, "job submit: argv[0] is required"};
    }
    if (spec.wall.admin_unwalled) {
        if (caps_ == nullptr || spec.principal.empty() || !caps_->granted(spec.principal, "jobs.unwalled")) {
            (void)audit_.record(AuditKind::capability_refused, spec.principal, "jobs.unwalled", "refused", spec.name);
            return Status{Code::invalid, 0, "job submit: unwalled job requires jobs.unwalled capability"};
        }
    } else {
        if (spec.wall.profile_id.empty()) {
            (void)audit_.record(AuditKind::capability_refused, spec.principal, "wall.required", "refused", spec.name);
            return Status{Code::invalid, 0, "job submit: non-admin job requires a non-empty WallSpec.profile_id"};
        }
        if (wall_ == nullptr) {
            (void)audit_.record(AuditKind::capability_refused, spec.principal, "wall.enforcer", "refused", spec.name);
            return Status{Code::invalid, 0, "job submit: non-admin job requires a WallEnforcer"};
        }
    }
    if (spec.wall.allow_network) {
        if (caps_ == nullptr || spec.principal.empty() || !caps_->granted(spec.principal, "jobs.network")) {
            (void)audit_.record(AuditKind::capability_refused, spec.principal, "jobs.network", "refused", spec.name);
            return Status{Code::invalid, 0, "job submit: allow_network requires jobs.network capability"};
        }
    }

    core::held::SpawnRequest req;
    req.kind = spec.name.empty() ? "job" : spec.name;
    req.argv = spec.argv;
    req.inherit_environment = spec.inherit_environment;
    req.environment = spec.environment;
    req.directory = spec.directory;
    req.channels.push_back({{0}, std::string(kStdinChannel), {}, {}});
    req.channels.push_back({{1}, std::string(kStdoutChannel), {}, {}});
    req.channels.push_back({{2}, std::string(kStderrChannel), {}, {}});
    if (!spec.wall.admin_unwalled) {
        const std::vector<std::string> orig_argv = req.argv;
        Status ws = wall_->wrap(spec.wall, req);
        if (!ws.ok()) {
            (void)audit_.record(AuditKind::capability_refused, spec.principal, "wall.wrap", "refused", ws.what);
            return ws;
        }
        if (req.argv.empty() || req.argv[0].empty()) {
            (void)audit_.record(AuditKind::capability_refused, spec.principal, "wall.wrap", "refused", "empty wrapped argv");
            return Status{Code::invalid, 0, "job submit: wall wrapper produced empty argv"};
        }
        if (req.argv == orig_argv) {
            (void)audit_.record(AuditKind::capability_refused, spec.principal, "wall.wrap", "refused", "unchanged argv");
            return Status{Code::invalid, 0, "job submit: wall wrapper left argv unchanged (no-op wall refused)"};
        }
    }

    core::held::HeldInfo hinfo;
    Status hs = held_.spawn(req, hinfo);
    if (!hs.ok()) return hs;

    const std::uint64_t job_id = next_id_++;
    Status ss = store_->save_next_id(next_id_);
    if (!ss.ok()) {
        ExitStatus ignored;
        (void)held_.stop(hinfo.record.id, ignored);
        (void)held_.retire(hinfo.record.id);
        return ss;
    }

    Entry entry{JobRecord{}, LogRing(spec.log_capacity_bytes), {}, {},
                spec.max_drain_bytes > 0 ? spec.max_drain_bytes : (16u * 1024u * 1024u), 0, {}, {}};
    entry.record.id = job_id;
    entry.record.held_id = hinfo.record.id;
    entry.record.held_token = hinfo.record.token;
    entry.record.pid = hinfo.record.pid;
    entry.record.started_unix = clock_.now_seconds();
    entry.record.principal = spec.principal;
    entry.record.name = req.kind;
    entry.record.session_id = spec.session_id;
    entry.record.wall = spec.wall;
    entry.record.state = JobState::running;
    entry.record.log_file_path = spec.log_file_path;

    Status ls = lend_into(entry);
    if (!ls.ok()) {
        ExitStatus ignored;
        (void)held_.stop(hinfo.record.id, ignored);
        (void)held_.retire(hinfo.record.id);
        return ls;
    }
    if (entry.record.state == JobState::exited) {
        drain_handles(entry);
        flush_redactor(entry);
        entry.lent_handles.clear();
        (void)held_.retire(entry.record.held_id);
    }
    if (!(ss = store_->upsert(entry.record)).ok()) {
        ExitStatus ignored;
        (void)held_.stop(hinfo.record.id, ignored);
        (void)held_.retire(hinfo.record.id);
        return ss;
    }
    if (ended_work_ != nullptr && !spec.session_id.empty()) {
        (void)ended_work_->start_session(spec.session_id);
    }
    out = entry.record;
    entries_.push_back(std::move(entry));
    return audit_.record(AuditKind::job_spawn, spec.principal, "job-" + std::to_string(job_id), "ok",
                         "held=" + std::to_string(out.held_id) + ",wall=" +
                         (spec.wall.admin_unwalled ? "admin" : spec.wall.profile_id));
}

Status JobManager::poll(std::uint64_t job_id, JobRecord& out) {
    Entry* e = find(job_id);
    if (e == nullptr) return Status{Code::not_found, 0, "job poll: not found"};
    if (e->record.state == JobState::running) {
        core::held::HeldInfo hinfo;
        Status s = held_.poll(e->record.held_id, hinfo);
        if (!s.ok()) return s;
        if (hinfo.record.state == core::held::State::exited) {
            e->record.state = JobState::exited;
            e->record.has_exit_status = hinfo.record.has_exit_status;
            e->record.exit_status = hinfo.record.exit_status;
            e->record.ended_unix = clock_.now_seconds();
            drain_handles(*e);
            flush_redactor(*e);
            e->lent_handles.clear();
            (void)held_.retire(e->record.held_id);
            Status ps = store_->upsert(e->record);
            if (!ps.ok()) return ps;
            (void)audit_.record(AuditKind::job_exit, e->record.principal, "job-" + std::to_string(job_id), "exited",
                          "code=" + std::to_string(e->record.exit_status.code));
            (void)record_end_line(*e, EndedOutcome::finished_on_own);
        } else {
            drain_handles(*e, false);
        }
    }
    out = e->record;
    return Status{};
}

Status JobManager::poll_all() {
    for (Entry& e : entries_) {
        if (e.record.state == JobState::running) {
            JobRecord ignored;
            Status s = poll(e.record.id, ignored);
            if (!s.ok()) return s;
        }
    }
    return Status{};
}

Status JobManager::cancel(std::uint64_t job_id, JobRecord& out) {
    Entry* e = find(job_id);
    if (e == nullptr) return Status{Code::not_found, 0, "job cancel: not found"};
    if (e->record.state != JobState::running) {
        return Status{Code::closed, 0, "job cancel: job is already " + std::string(job_state_name(e->record.state))};
    }
    ExitStatus st;
    Status s = held_.stop(e->record.held_id, st);
    if (!s.ok()) return s;
    e->record.state = JobState::cancelled;
    e->record.has_exit_status = true;
    e->record.exit_status = st;
    e->record.ended_unix = clock_.now_seconds();
    drain_handles(*e);
    flush_redactor(*e);
    e->lent_handles.clear();
    (void)held_.retire(e->record.held_id);
    Status ps = store_->upsert(e->record);
    if (!ps.ok()) return ps;
    out = e->record;
    (void)audit_.record(AuditKind::job_cancel, e->record.principal, "job-" + std::to_string(job_id), "cancelled");
    (void)record_end_line(*e, EndedOutcome::ended);
    return Status{};
}

Status JobManager::adopt_swap() {
    entries_.clear();
    std::vector<JobRecord> loaded;
    Status s = store_->load(next_id_, loaded);
    if (!s.ok()) return s;
    std::set<std::string> live_sessions;
    for (JobRecord& rec : loaded) {
        Entry e{rec, LogRing(65536), {}, {},
                16u * 1024u * 1024u, 0, {}, {}};
        if (e.record.state == JobState::running) {
            core::held::HeldInfo hi;
            Status as = held_.adopt({e.record.held_id, e.record.held_token, e.record.pid}, hi);
            if (!as.ok()) {
                // Prior core restarted or process gone: mark lost, NEVER restart unasked.
                e.record.state = JobState::lost;
                e.record.ended_unix = clock_.now_seconds();
                Status ps = store_->upsert(e.record);
                if (!ps.ok()) return ps;
                (void)audit_.record(AuditKind::job_exit, e.record.principal, "job-" + std::to_string(e.record.id), "lost");
                (void)record_end_line(e, EndedOutcome::driver_unknown);
            } else {
                Status ls = lend_into(e);
                if (!ls.ok()) return ls;
                if (e.record.state == JobState::exited) {
                    drain_handles(e);
                    flush_redactor(e);
                    e.lent_handles.clear();
                    (void)held_.retire(e.record.held_id);
                    Status ps = store_->upsert(e.record);
                    if (!ps.ok()) return ps;
                    (void)audit_.record(AuditKind::job_exit, e.record.principal, "job-" + std::to_string(e.record.id), "exited");
                    (void)record_end_line(e, EndedOutcome::finished_on_own);
                } else {
                    if (!e.record.session_id.empty()) {
                        live_sessions.insert(e.record.session_id);
                    }
                    (void)audit_.record(AuditKind::job_adopt, e.record.principal, "job-" + std::to_string(e.record.id), "ok");
                }
            }
        }
        entries_.push_back(std::move(e));
    }
    if (ended_work_ != nullptr) {
        Status es = ended_work_->adopt_across_swap(live_sessions);
        if (!es.ok()) return es;
    }
    return Status{};
}

Status JobManager::drain_exited_logs(std::uint64_t job_id) {
    Entry* e = find(job_id);
    if (e == nullptr) return Status{Code::not_found, 0, "job drain_exited_logs: not found"};
    if (e->record.state == JobState::running) return Status{Code::busy, 0, "job still running"};
    drain_handles(*e);
    flush_redactor(*e);
    return Status{};
}

Status JobManager::append_log(std::uint64_t job_id, const std::string& bytes, int stream) {
    Entry* e = find(job_id);
    if (e == nullptr) return Status{Code::not_found, 0, "job append_log: not found"};
    write_redacted_bytes(*e, bytes, stream > 0 ? static_cast<std::size_t>(stream) : 0u);
    return Status{};
}

std::string JobManager::tail_log(std::uint64_t job_id) const {
    const Entry* e = find(job_id);
    return e == nullptr ? std::string() : e->ring.snapshot();
}

std::vector<JobManager::OutputHandle> JobManager::output_handles(std::uint64_t job_id) {
    std::vector<OutputHandle> out;
    Entry* e = find(job_id);
    if (e == nullptr) return out;
    for (const OutputChannel& oc : e->outputs) {
        if (oc.index < e->lent_handles.size() && e->lent_handles[oc.index].valid()) {
            out.push_back({&e->lent_handles[oc.index], static_cast<int>(oc.stream)});
        }
    }
    return out;
}

std::vector<Handle*> JobManager::lent_handles(std::uint64_t job_id) {
    std::vector<Handle*> out;
    Entry* e = find(job_id);
    if (e == nullptr) return out;
    for (Handle& h : e->lent_handles) out.push_back(&h);
    return out;
}

Status JobManager::get(std::uint64_t job_id, JobRecord& out) const {
    const Entry* e = find(job_id);
    if (e == nullptr) return Status{Code::not_found, 0, "job get: not found"};
    out = e->record;
    return Status{};
}

std::vector<JobRecord> JobManager::list() const {
    std::vector<JobRecord> out;
    out.reserve(entries_.size());
    for (const Entry& e : entries_) out.push_back(e.record);
    return out;
}

}  // namespace nexus::app::jobs
