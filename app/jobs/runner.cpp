#include "jobs/jobs.h"

#include "jobs/audit_gate.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#endif
#endif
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

bool read_process_start_time(std::int64_t pid, std::uint64_t& out) noexcept {
    out = 0;
    if (pid <= 1) return false;
#if defined(_WIN32)
    HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr) return false;
    FILETIME ct{}, et{}, kt{}, ut{};
    const BOOL ok = ::GetProcessTimes(h, &ct, &et, &kt, &ut);
    ::CloseHandle(h);
    if (!ok) return false;
    out = (static_cast<std::uint64_t>(ct.dwHighDateTime) << 32) | static_cast<std::uint64_t>(ct.dwLowDateTime);
    return out != 0;
#elif defined(__APPLE__)
    struct proc_bsdinfo info{};
    const int n = ::proc_pidinfo(static_cast<int>(pid), PROC_PIDTBSDINFO, 0, &info, static_cast<int>(sizeof(info)));
    if (n != static_cast<int>(sizeof(info))) return false;
    out = static_cast<std::uint64_t>(info.pbi_start_tvsec) * 1000000ULL +
          static_cast<std::uint64_t>(info.pbi_start_tvusec);
    return out != 0;
#elif defined(__linux__)
    std::ifstream in("/proc/" + std::to_string(pid) + "/stat");
    if (!in) return false;
    std::string line;
    std::getline(in, line);
    const std::size_t rparen = line.rfind(')');
    if (rparen == std::string::npos || rparen + 2 >= line.size()) return false;
    std::istringstream iss(line.substr(rparen + 2));
    std::string tok;
    // After ") ", token 0 is field 3 (state); field 22 (starttime) is token 19.
    for (int i = 0; i <= 19; ++i) {
        if (!(iss >> tok)) return false;
    }
    char* end = nullptr;
    const unsigned long long val = std::strtoull(tok.c_str(), &end, 10);
    if (end == tok.c_str() || *end != '\0' || val == 0) return false;
    out = static_cast<std::uint64_t>(val);
    return true;
#else
    return false;
#endif
}

bool read_process_pgid(std::int64_t pid, std::int64_t& out) noexcept {
    out = 0;
    if (pid <= 1) return false;
#if defined(_WIN32)
    return false;
#else
    const pid_t p = ::getpgid(static_cast<pid_t>(pid));
    if (p <= 0) return false;
    out = static_cast<std::int64_t>(p);
    return true;
#endif
}

HeldTokenInEnviron held_token_in_environ(const std::string& environ_bytes, const std::string& token) noexcept {
    if (token.empty()) return HeldTokenInEnviron::absent;
    if (environ_bytes.empty()) return HeldTokenInEnviron::no_environment;
    const std::string needle = "NEXUS_CORE_HELD=" + token;
    std::size_t at = 0;
    while (at < environ_bytes.size()) {
        std::size_t end = environ_bytes.find('\0', at);
        if (end == std::string::npos) end = environ_bytes.size();
        if (end - at == needle.size() && environ_bytes.compare(at, needle.size(), needle) == 0) {
            return HeldTokenInEnviron::present;
        }
        at = end + 1;
    }
    return HeldTokenInEnviron::absent;
}

namespace {

#if defined(__linux__)
// A /proc/<pid>/environ that cannot be opened (no such process, or not ours to read) is `absent`.
HeldTokenInEnviron linux_proc_held_token(std::int64_t pid, const std::string& token) noexcept {
    if (pid <= 1 || token.empty()) return HeldTokenInEnviron::absent;
    std::ifstream in("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
    if (!in) return HeldTokenInEnviron::absent;
    std::ostringstream bytes;
    bytes << in.rdbuf();
    return held_token_in_environ(bytes.str(), token);
}
#endif

// Verified termination of an unadopted job child on restart recovery.
// Never signals a bare PID: requires recorded start time match (+ NEXUS_CORE_HELD token on Linux)
// and only signals a process group when the child is verified to be its own group leader.
void terminate_orphan_job(const JobRecord& rec) noexcept {
    if (rec.pid <= 1) return;
    if (rec.proc_start_time == 0) {
        std::fprintf(stderr, "nexus jobs: no process start time recorded, skipping kill (job=%llu pid=%lld)\n",
                     static_cast<unsigned long long>(rec.id), static_cast<long long>(rec.pid));
        return;
    }
    std::uint64_t live_start = 0;
    if (!read_process_start_time(rec.pid, live_start) || live_start != rec.proc_start_time) {
        std::fprintf(stderr, "nexus jobs: pid reused, not ours (job=%llu pid=%lld)\n",
                     static_cast<unsigned long long>(rec.id), static_cast<long long>(rec.pid));
        return;
    }
#if defined(__linux__)
    const HeldTokenInEnviron held = linux_proc_held_token(rec.pid, rec.held_token);
    if (held == HeldTokenInEnviron::no_environment) {
        // Not adopted and not killed, as for a reused pid: only the reason said differs.
        std::fprintf(stderr,
                     "nexus jobs: process has no environment yet (still starting, or ended), cannot be verified, "
                     "skipping kill (job=%llu pid=%lld)\n",
                     static_cast<unsigned long long>(rec.id), static_cast<long long>(rec.pid));
        return;
    }
    if (held != HeldTokenInEnviron::present) {
        std::fprintf(stderr, "nexus jobs: pid reused, not ours (job=%llu pid=%lld)\n",
                     static_cast<unsigned long long>(rec.id), static_cast<long long>(rec.pid));
        return;
    }
#endif
#if defined(_WIN32)
    if (static_cast<DWORD>(rec.pid) == ::GetCurrentProcessId()) return;
    HANDLE h = ::OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                             static_cast<DWORD>(rec.pid));
    if (h != nullptr) {
        FILETIME ct{}, et{}, kt{}, ut{};
        if (::GetProcessTimes(h, &ct, &et, &kt, &ut)) {
            const std::uint64_t hstart = (static_cast<std::uint64_t>(ct.dwHighDateTime) << 32) |
                                         static_cast<std::uint64_t>(ct.dwLowDateTime);
            if (hstart == rec.proc_start_time) {
                (void)::TerminateProcess(h, 1);
            }
        }
        ::CloseHandle(h);
    }
#else
    const pid_t target = static_cast<pid_t>(rec.pid);
    if (target == ::getpid()) return;
    const bool verified_group_leader =
        (rec.pgid > 1 && rec.pgid == rec.pid && ::getpgid(target) == static_cast<pid_t>(rec.pgid));
    const pid_t sig_target = verified_group_leader ? -target : target;
    (void)::kill(sig_target, SIGTERM);
    for (int i = 0; i < 25; ++i) {
        (void)::waitpid(target, nullptr, WNOHANG);
        if (::kill(target, 0) != 0 && errno == ESRCH) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::uint64_t recheck_start = 0;
    bool still_ours = read_process_start_time(rec.pid, recheck_start) && recheck_start == rec.proc_start_time;
#if defined(__linux__)
    if (still_ours) still_ours = linux_proc_held_token(rec.pid, rec.held_token) == HeldTokenInEnviron::present;
#endif
    if (still_ours) {
        (void)::kill(sig_target, SIGKILL);
    }
    (void)::waitpid(target, nullptr, WNOHANG);
#endif
}

}  // namespace

const char* job_state_name(JobState state) {
    switch (state) {
        case JobState::running: return "running";
        case JobState::exited: return "exited";
        case JobState::cancelled: return "cancelled";
        case JobState::lost: return "lost";
        case JobState::starting: return "starting";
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
    EndedSessionState& current = get_or_create(session_id);
    if (current.live) return Status{};
    // Commit first: memory says live only once the store does (row 3.8, JOBS-9/JOBS-12).
    EndedSessionState st = current;
    st.live = true;
    if (Status s = persist(st); !s.ok()) return s;
    current = std::move(st);
    return Status{};
}

Status EndedWorkTracker::note_session_ended(const std::string& session_id, const std::vector<EndedWorkLine>& lines,
                                            std::uint64_t job_id) {
    if (session_id.empty()) return Status{Code::invalid, 0, "ended-work: empty session_id"};
    auto& current = get_or_create(session_id);
    EndedSessionState st = current;
    if (job_id != 0) {
        const auto key = std::to_string(job_id);
        const auto& receipts = st.job_receipts;
        if (std::find(receipts.begin(), receipts.end(), key) != receipts.end()) return {};
        st.job_receipts.push_back(key);
    }
    st.live = false;
    for (const EndedWorkLine& l : lines) push_capped(st.pending_lines, st.overflow_count, l);
    if (st.carried_notice_id != 0) {
        st.repeated = true;
        st.carried_notice_id = 0;
    }
    st.arrived = false;
    promote_later(st);
    if (Status s = persist(st); !s.ok()) return s;
    current = std::move(st);
    return {};
}

void EndedWorkTracker::forget_job_receipt(const std::string& session_id, std::uint64_t job_id) {
    // Once the job row acknowledges delivery, the next session write may drop the receipt.
    if (auto* st = find(session_id); st && !st->job_receipts.empty()) {
        auto& receipts = st->job_receipts;
        receipts.erase(std::remove(receipts.begin(), receipts.end(), std::to_string(job_id)), receipts.end());
    }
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
    const EndedSessionState before = *st;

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
    if (Status as = audit_.record(AuditKind::ended_notice, session_id, "ended-work-" + std::to_string(out_notice_id),
                                  "written");
        !as.ok()) {
        // Fail closed: a notice whose record was not written is not given; the session is as it was before.
        *st = before;
        const Status undo = persist(*st);
        out_notice_id = 0;
        out_block.clear();
        out_has_notice = false;
        return audit_gate::undone("ended-work notice", as, undo);
    }
    return Status{};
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
    const EndedSessionState before = *st;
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
    if (Status as = audit_.record(AuditKind::ended_notice, session_id, "ended-work-" + std::to_string(notice_id),
                                  "confirmed");
        !as.ok()) {
        // Fail closed: the ended-work lines are not dropped on a confirmation the log does not hold. The notice stays
        // owed and carried, so it is confirmed again or given again after a restart: a repeat, never a loss.
        *st = before;
        return audit_gate::undone("ended-work confirm", as, persist(*st));
    }
    return Status{};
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
    if (lr.info.record.state == core::held::State::exited &&
        (e.record.state == JobState::running || e.record.state == JobState::starting)) {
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
        // An observation, not an action: the cap already held and the marker is in the log. drain_handles has no
        // way to answer, so a failed record here goes untold (audit_gate.h).
        (void)audit_.record(AuditKind::job_exit, e.record.principal, "job-" + std::to_string(e.record.id),
                            "log_truncated", "cap=" + std::to_string(max_bytes));
    }
}

Status JobManager::record_end_line(const Entry& e, EndedOutcome outcome) {
    if (ended_work_ == nullptr || e.record.session_id.empty()) return Status{};
    EndedWorkLine line;
    line.label = e.record.name.empty() ? ("job-" + std::to_string(e.record.id)) : e.record.name;
    line.pid = e.record.pid;
    line.outcome = outcome;
    line.at_unix = e.record.ended_unix > 0 ? e.record.ended_unix : clock_.now_seconds();
    line.verified_at_unix = line.outcome == EndedOutcome::ended ? line.at_unix : 0;
    return ended_work_->note_session_ended(e.record.session_id, {line}, e.record.report_pending ? e.record.id : 0);
}

Status JobManager::submit(const JobSpec& spec, JobRecord& out) {
    if (spec.argv.empty() || spec.argv[0].empty()) {
        return Status{Code::invalid, 0, "job submit: argv[0] is required"};
    }
    if (spec.wall.admin_unwalled) {
        if (caps_ == nullptr || spec.principal.empty() || !caps_->granted(spec.principal, "jobs.unwalled")) {
            const Status as = audit_.record(AuditKind::capability_refused, spec.principal, "jobs.unwalled", "refused", spec.name);
            return audit_gate::refused(Status{Code::invalid, 0, "job submit: unwalled job requires jobs.unwalled capability"}, as);
        }
    } else {
        if (spec.wall.profile_id.empty()) {
            const Status as = audit_.record(AuditKind::capability_refused, spec.principal, "wall.required", "refused", spec.name);
            return audit_gate::refused(Status{Code::invalid, 0, "job submit: non-admin job requires a non-empty WallSpec.profile_id"}, as);
        }
        if (wall_ == nullptr) {
            const Status as = audit_.record(AuditKind::capability_refused, spec.principal, "wall.enforcer", "refused", spec.name);
            return audit_gate::refused(Status{Code::invalid, 0, "job submit: non-admin job requires a WallEnforcer"}, as);
        }
    }
    if (spec.wall.allow_network) {
        if (caps_ == nullptr || spec.principal.empty() || !caps_->granted(spec.principal, "jobs.network")) {
            const Status as = audit_.record(AuditKind::capability_refused, spec.principal, "jobs.network", "refused", spec.name);
            return audit_gate::refused(Status{Code::invalid, 0, "job submit: allow_network requires jobs.network capability"}, as);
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
            return audit_gate::refused(
                ws, audit_.record(AuditKind::capability_refused, spec.principal, "wall.wrap", "refused", ws.what));
        }
        if (req.argv.empty() || req.argv[0].empty()) {
            const Status as =
                audit_.record(AuditKind::capability_refused, spec.principal, "wall.wrap", "refused", "empty wrapped argv");
            return audit_gate::refused(Status{Code::invalid, 0, "job submit: wall wrapper produced empty argv"}, as);
        }
        if (req.argv == orig_argv) {
            const Status as =
                audit_.record(AuditKind::capability_refused, spec.principal, "wall.wrap", "refused", "unchanged argv");
            return audit_gate::refused(
                Status{Code::invalid, 0, "job submit: wall wrapper left argv unchanged (no-op wall refused)"}, as);
        }
    }

    // Write-row-first: allocate id and persist a durable `starting` row BEFORE spawning
    // so a crash between spawn and post-spawn update never leaves an unrecorded orphan.
    const std::uint64_t job_id = next_id_++;
    Status ss = store_->save_next_id(next_id_);
    if (!ss.ok()) return ss;

    // Fail closed: a job whose spawn cannot be audited is never started (audit_gate.h).
    const std::string wall_name = spec.wall.admin_unwalled ? "admin" : spec.wall.profile_id;
    if (Status as = audit_.record(AuditKind::job_spawn, spec.principal, "job-" + std::to_string(job_id), "intent",
                                  "wall=" + wall_name + ",name=" + req.kind);
        !as.ok()) {
        return audit_gate::not_done("job submit", as);
    }

    Entry entry{JobRecord{}, LogRing(spec.log_capacity_bytes), {}, {},
                spec.max_drain_bytes > 0 ? spec.max_drain_bytes : (16u * 1024u * 1024u), 0, {}, {}};
    entry.record.id = job_id;
    entry.record.started_unix = clock_.now_seconds();
    entry.record.principal = spec.principal;
    entry.record.name = req.kind;
    entry.record.session_id = spec.session_id;
    entry.record.wall = spec.wall;
    entry.record.state = JobState::starting;
    entry.record.log_file_path = spec.log_file_path;
    if (!(ss = store_->upsert(entry.record)).ok()) return ss;

    core::held::HeldInfo hinfo;
    Status hs = held_.spawn(req, hinfo);
    if (!hs.ok()) {
        entry.record.state = JobState::lost;
        entry.record.ended_unix = clock_.now_seconds();
        if (Status ls = store_->upsert(entry.record); !ls.ok()) return ls;
        return hs;
    }

    // Persist OS pid + held_id onto the durable `starting` row immediately after spawn so any crash
    // before transitioning to `running` can still locate and terminate or adopt the spawned child.
    entry.record.held_id = hinfo.record.id;
    entry.record.held_token = hinfo.record.token;
    entry.record.pid = hinfo.record.pid;
    (void)read_process_start_time(entry.record.pid, entry.record.proc_start_time);
    (void)read_process_pgid(entry.record.pid, entry.record.pgid);
    if (!(ss = store_->upsert(entry.record)).ok()) {
        // The store refused: nothing more is written (the engine fails stop on it). The child is stopped so it never
        // runs unwatched; the starting row has no held id, so its exit has no reader and is retired.
        ExitStatus ignored;
        (void)held_.stop(hinfo.record.id, ignored);
        (void)held_.retire(hinfo.record.id);
        return ss;
    }

    entry.record.state = JobState::running;

    Status ls = lend_into(entry);
    if (!ls.ok()) {
        // Stop the child, commit it lost, and only then retire its exit.
        ExitStatus ignored;
        (void)held_.stop(hinfo.record.id, ignored);
        entry.record.state = JobState::lost;
        entry.record.ended_unix = clock_.now_seconds();
        if (Status us = store_->upsert(entry.record); !us.ok()) return us;
        (void)held_.retire(hinfo.record.id);
        return ls;
    }
    if (entry.record.state == JobState::exited) {
        entry.record.report_pending = true;
        drain_handles(entry);
        flush_redactor(entry);
        entry.lent_handles.clear();
    }
    if (!(ss = store_->upsert(entry.record)).ok()) {
        // The store refused: the caller is told the failure and nothing else, and nothing more is written (the engine
        // fails stop on it, row 3.8). An exit already seen stays held, unretired, for the store's next reader (a
        // live-core adoption finds the starting row and its held id); a running child is stopped, never left unwatched.
        if (entry.record.state != JobState::exited) {
            ExitStatus ignored;
            (void)held_.stop(hinfo.record.id, ignored);
            (void)held_.retire(hinfo.record.id);
        }
        return ss;
    }
    const bool exited = entry.record.state == JobState::exited;
    const Status spawn = audit_.record(AuditKind::job_spawn, spec.principal, "job-" + std::to_string(job_id), "ok",
                                       "held=" + std::to_string(entry.record.held_id) + ",wall=" + wall_name);
    if (!spawn.ok() && !exited) {
        ExitStatus ignored;
        Status undo = held_.stop(entry.record.held_id, ignored);
        if (undo.ok()) {
            entry.record.state = JobState::lost;
            entry.record.ended_unix = clock_.now_seconds();
            undo = store_->upsert(entry.record);
            if (undo.ok()) undo = held_.retire(entry.record.held_id);
        }
        return audit_gate::undone("job submit", spawn, undo);
    }

    // An already completed job cannot be rolled back. Deliver its outcome even if the spawn audit failed.
    out = entry.record;
    entries_.push_back(std::move(entry));
    Status result = spawn.ok() ? Status{} : audit_gate::done_unrecorded("job submit", spawn);
    if (ended_work_ != nullptr && !spec.session_id.empty()) {
        result = audit_gate::first_failure(result, ended_work_->start_session(spec.session_id));
    }
    if (exited) result = audit_gate::first_failure(result, report_terminal(entries_.back()));
    return result;
}

Status JobManager::report_terminal(Entry& e, bool replay) {
    // The terminal row carries the obligation even across a cold restart (no held table).
    // A crash can split any two writes below. Replay recognizes an existing audit by job id
    // and the notice by the receipt in the same durable session record as its line.
    auto& row = e.record;
    const bool lost = row.state == JobState::lost;
    const bool cancelled = row.state == JobState::cancelled;
    const auto kind = cancelled ? AuditKind::job_cancel : AuditKind::job_exit;
    const char* outcome = lost ? "lost" : (cancelled ? "cancelled" : "exited");
    const std::string subject = "job-" + std::to_string(row.id);
    bool logged = false;
    if (replay) {
        for (const auto& r : audit_.entries()) {
            if (r.kind == kind && r.subject == subject && r.outcome == outcome) {
                logged = true;
                break;
            }
        }
    }
    Status result;
    if (!logged) {
        Status s = audit_.record(kind, row.principal, subject, outcome,
                                 (cancelled || lost) ? "" : "code=" + std::to_string(row.exit_status.code));
        if (!s.ok()) result = audit_gate::done_unrecorded(cancelled ? "job cancel" : "job exit", s);
    }
    const auto reason = lost ? EndedOutcome::driver_unknown
                             : (cancelled ? EndedOutcome::ended : EndedOutcome::finished_on_own);
    Status line = record_end_line(e, reason);
    if (!line.ok()) return audit_gate::first_failure(result, line);

    core::held::HeldInfo hi;
    if (!lost && held_.get(row.held_id, hi).ok() && hi.record.state == core::held::State::exited &&
        !row.held_token.empty() && hi.record.token == row.held_token && hi.record.pid == row.pid) {
        result = audit_gate::first_failure(result, held_.retire(row.held_id));
    }
    if (!result.ok()) return result;
    JobRecord done = row;
    done.report_pending = false;
    if (Status s = store_->upsert(done); !s.ok()) return s;
    row.report_pending = false;
    if (ended_work_) ended_work_->forget_job_receipt(row.session_id, row.id);
    return {};
}

Status JobManager::save_terminal(Entry& e, JobState state, bool has_status, ExitStatus status) {
    // Commit first (row 3.8): the terminal row, carrying the report it owes, is written before memory, the held exit,
    // the audit log or the ended-work notice change. A refused write leaves all of them as they were and is answered as
    // the failure; the engine fails stop on it, and the held exit stays for whoever reads the store next. No retry.
    // The output is read first: it only moves to the log, and once the row is terminal nobody reads those pipes again.
    drain_handles(e);
    flush_redactor(e);
    JobRecord next = e.record;
    next.state = state;
    next.report_pending = true;
    next.has_exit_status = has_status;
    next.exit_status = status;
    next.ended_unix = clock_.now_seconds();
    if (Status s = store_->upsert(next); !s.ok()) return s;
    e.record = std::move(next);
    e.lent_handles.clear();
    return report_terminal(e);
}

Status JobManager::poll(std::uint64_t job_id, JobRecord& out) {
    Entry* e = find(job_id);
    if (e == nullptr) return Status{Code::not_found, 0, "job poll: not found"};
    if (e->record.state == JobState::running) {
        core::held::HeldInfo hinfo;
        Status s = held_.poll(e->record.held_id, hinfo);
        if (!s.ok()) return s;
        if (hinfo.record.state == core::held::State::exited) {
            s = save_terminal(*e, JobState::exited, hinfo.record.has_exit_status, hinfo.record.exit_status);
            out = e->record;
            return s;
        } else {
            drain_handles(*e, false);
        }
    }
    out = e->record;
    return Status{};
}

Status JobManager::poll_all() {
    // A failed commit ends the pass at once (the engine fails stop on it); only an exit whose audit record alone failed
    // (done_unrecorded: its row and notice committed) lets the other jobs be polled. A report left owed is replayed from
    // the store by the next adopt_swap, never retried here.
    Status first_failure;
    for (Entry& e : entries_) {
        if (e.record.state != JobState::running) continue;
        JobRecord ignored;
        const Status s = poll(e.record.id, ignored);
        if (!s.ok() && !audit_gate::is_done_unrecorded(s)) return s;
        first_failure = audit_gate::first_failure(first_failure, s);
    }
    return first_failure;
}

Status JobManager::cancel(std::uint64_t job_id, JobRecord& out) {
    Entry* e = find(job_id);
    if (e == nullptr) return Status{Code::not_found, 0, "job cancel: not found"};
    if (e->record.state != JobState::running) {
        return Status{Code::closed, 0, "job cancel: job is already " + std::string(job_state_name(e->record.state))};
    }
    ExitStatus st;
    if (Status s = held_.stop(e->record.held_id, st); !s.ok()) return s;
    Status s = save_terminal(*e, JobState::cancelled, true, st);
    out = e->record;
    return s;
}

Status JobManager::adopt_swap() {
    entries_.clear();
    std::vector<JobRecord> loaded;
    Status s = store_->load(next_id_, loaded);
    if (!s.ok()) return s;
    std::set<std::string> live_sessions;
    Status first_failure;
    // Only an audit record's failure (done_unrecorded) lets the open go on; any other failure ends it at once, so nothing
    // more is written after a refused commit (the engine fails stop, row 3.8).
    auto note = [&first_failure](const Status& result) {
        if (!result.ok() && first_failure.ok()) first_failure = result;
        return result.ok() || audit_gate::is_done_unrecorded(result);
    };
    auto note_audit = [&note](const Status& result) {
        if (!result.ok()) note(audit_gate::done_unrecorded("job adopt", result));
    };
    for (JobRecord& rec : loaded) {
        Entry e{rec, LogRing(65536), {}, {},
                16u * 1024u * 1024u, 0, {}, {}};
        if (e.record.state == JobState::running || e.record.state == JobState::starting) {
            const bool was_starting = (e.record.state == JobState::starting);
            core::held::HeldInfo hi;
            Status as = (e.record.held_id != 0)
                            ? held_.adopt({e.record.held_id, e.record.held_token, e.record.pid}, hi)
                            : Status{Code::not_found, 0, "starting job has no live held handle"};
            if (!as.ok()) {
                // Prior core restarted or process gone: terminate any surviving orphan child, mark lost, NEVER auto-restart.
                if (e.record.pid > 1) terminate_orphan_job(e.record);
                e.record.state = JobState::lost;
                e.record.report_pending = true;
                e.record.ended_unix = clock_.now_seconds();
                Status ps = store_->upsert(e.record);
                if (!ps.ok()) return ps;
                if (const Status r = report_terminal(e); !note(r)) return r;
            } else {
                Status ls = lend_into(e);
                if (!ls.ok()) return ls;
                if (e.record.state == JobState::exited) {
                    e.record.report_pending = true;
                    drain_handles(e);
                    flush_redactor(e);
                    e.lent_handles.clear();
                    // Commit first: a refused write leaves the held exit held (never retired) and is the answer.
                    Status ps = store_->upsert(e.record);
                    if (!ps.ok()) return ps;
                    if (const Status r = report_terminal(e); !note(r)) return r;
                } else {
                    if (was_starting) {
                        e.record.state = JobState::running;
                        Status ps = store_->upsert(e.record);
                        if (!ps.ok()) return ps;
                    }
                    if (!e.record.session_id.empty()) {
                        live_sessions.insert(e.record.session_id);
                    }
                    note_audit(audit_.record(AuditKind::job_adopt, e.record.principal, "job-" + std::to_string(e.record.id), "ok"));
                }
            }
        } else if (rec.state == JobState::exited || rec.state == JobState::cancelled || rec.state == JobState::lost) {
            // A matching live exit can also belong to a row written before report_pending existed.
            core::held::HeldInfo hi;
            if (rec.state != JobState::lost && !rec.report_pending && rec.held_id != 0 && held_.get(rec.held_id, hi).ok() &&
                hi.record.state == core::held::State::exited && !rec.held_token.empty() &&
                hi.record.token == rec.held_token && hi.record.pid == rec.pid) {
                e.record.report_pending = true;
                if (Status ps = store_->upsert(e.record); !ps.ok()) return ps;
            }
            if (e.record.report_pending) {
                if (const Status r = report_terminal(e, true); !note(r)) return r;
            } else if (ended_work_) {
                ended_work_->forget_job_receipt(rec.session_id, rec.id);
            }
        }
        entries_.push_back(std::move(e));
    }
    // A refused notice is still owed. Do not replace it with a generic driver-unknown line.
    if (ended_work_ != nullptr && first_failure.ok()) {
        note(ended_work_->adopt_across_swap(live_sessions));
    }
    return first_failure;
}

Status JobManager::drain_exited_logs(std::uint64_t job_id) {
    Entry* e = find(job_id);
    if (e == nullptr) return Status{Code::not_found, 0, "job drain_exited_logs: not found"};
    if (e->record.state == JobState::running || e->record.state == JobState::starting) {
        return Status{Code::busy, 0, "job still running"};
    }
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
