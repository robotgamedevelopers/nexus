// One owned-work ledger (see job_ledger.h).
#include "app/engine/job_ledger.h"

#include "app/broker/ssh_job.h"
#include "app/bus/presence.h"
#include "jobs/audit_gate.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace nexus::app::engine {

namespace {

std::string utc_seconds(std::int64_t unix_seconds) {
    return bus::utc_time(static_cast<std::uint64_t>(unix_seconds < 0 ? 0 : unix_seconds) * 1000ULL);
}

std::string call_key(const std::string& ai, const std::string& host, const std::string& job) {
    return ai + "\n" + host + "\n" + job;
}

}  // namespace

bool EngineOwnedLedger::declare(const std::string& ai_name, const std::string& what, const std::string& until,
                                const std::string& how_to_stop, std::string& out_id, std::string& why) {
    out_id.clear();
    std::size_t held = 0;
    for (const jobs::OwnedEntry& e : ledger_.list(ai_name)) held += e.ssh_job.empty() ? 1 : 0;
    if (held >= kMaxOwnDeclarations) {
        why = "You hold " + std::to_string(held) + " declarations, the most there may be; release one first "
              "(nexus_own list shows them).";
        return false;
    }
    jobs::OwnedEntry entry;
    const jobs::Status s = ledger_.declare(ai_name, what, until, how_to_stop, entry);
    if (!s.ok()) {
        why = s.what;
        return false;
    }
    out_id = entry.id;
    return true;
}

bool EngineOwnedLedger::release(const std::string& ai_name, const std::string& id, std::string& why) {
    const jobs::Status s = ledger_.release(ai_name, id);
    if (s.ok() || jobs::audit_gate::is_done_unrecorded(s)) return true;
    why = s.code == jobs::Code::not_found ? "unknown work item " + id : s.what;
    return false;
}

std::vector<broker::OwnedWorkItem> EngineOwnedLedger::list(const std::string& ai_name) const {
    std::vector<broker::OwnedWorkItem> out;
    for (const jobs::OwnedEntry& e : ledger_.list(ai_name)) {
        out.push_back({e.id, e.owner, e.what, e.until_unix > 0 ? utc_seconds(e.until_unix) : std::string(), e.how_to_stop});
    }
    return out;
}

bool EngineOwnedLedger::ssh_job_started(const std::string& ai_name, const std::string& host, const std::string& job_id,
                                        const std::string& command, std::string& why) {
    const std::string bare = broker::ssh_job::job_what(host, job_id, {});
    const std::string what = broker::ssh_job::job_what(host, job_id, command);
    jobs::OwnedEntry entry;
    const jobs::Status s = ledger_.note_ssh_job_started(
        ai_name, host, job_id, what.size() > bare.size() + 2 ? what.substr(bare.size() + 2) : std::string(), entry);
    if (!s.ok()) why = s.what;
    return s.ok();
}

void EngineOwnedLedger::ssh_job_finished(const std::string& ai_name, const std::string& host, const std::string& job_id) {
    // One the store does not let go stays, and the next sweep asks its machine again.
    (void)ledger_.note_ssh_job_finished(ai_name, host, job_id);
}

namespace {

std::string line_of(const jobs::OwnedEntry& e, const std::string& state) {
    std::string line = e.id + ": " + e.what + " (declared " + utc_seconds(e.declared_unix);
    if (e.until_unix != 0) line += (e.past_until ? ", past its until time " : ", until ") + utc_seconds(e.until_unix);
    return line + "). To stop: " + (e.how_to_stop.empty() ? std::string("not given") : e.how_to_stop) + ". " +
           (state.empty() ? "Its state now: unknown to nexus, which cannot see it; check it before starting it again" : state);
}

}  // namespace

std::vector<std::string> left_running_lines(const jobs::OwnedLedger& ledger, const std::string& ai,
                                            const std::map<std::string, std::string>& states) {
    std::vector<std::string> out;
    for (const jobs::OwnedEntry& e : ledger.list(ai)) {
        const auto said = states.find(e.id);
        out.push_back(line_of(e, said == states.end() ? std::string() : said->second));
    }
    return out;
}

std::vector<std::string> JobSweeps::lines(const std::string& ai) const {
    const auto it = said_.find(ai);
    if (it == said_.end()) return left_running_lines(ledger_, ai);
    std::vector<std::string> out = left_running_lines(ledger_, ai, it->second.states);
    out.insert(out.end(), it->second.ended.begin(), it->second.ended.end());
    return out;
}

void JobSweeps::told(const std::string& ai, const std::vector<std::string>& lines) {
    const auto it = said_.find(ai);
    if (it == said_.end()) return;
    std::vector<std::string>& ended = it->second.ended;
    ended.erase(std::remove_if(ended.begin(), ended.end(),
                               [&lines](const std::string& e) { return std::find(lines.begin(), lines.end(), e) != lines.end(); }),
                ended.end());
}

bool JobSweeps::held(const std::string& ai, const std::string& own_id) const {
    for (const jobs::OwnedEntry& e : ledger_.list(ai)) {
        if (e.id == own_id) return true;
    }
    return false;
}

// After an answer the sweep took, for a job that was on the ledger until then.
void JobSweeps::note(const std::string& ai, const jobs::OwnedEntry& job, const broker::ssh_job::MachineAnswer& said) {
    using broker::ssh_job::MachineSays;
    Said& mine = said_[ai];
    const std::string& host = job.ssh_host;
    const std::string how = "nexus_ssh action wait, host " + host + ", job " + job.ssh_job;
    const bool on = held(ai, job.id);
    std::string state = "Its state when nexus last asked " + host + ": ";
    switch (said.says) {
        case MachineSays::running:
            state += "still running there. Wait for it with " + how + "; do not start it again";
            break;
        case MachineSays::unreached:
            state = "Its state now: unknown to nexus, which cannot see it; check it before starting it again (" + host +
                    " did not answer when nexus last asked)";
            break;
        case MachineSays::exited:
            state += (said.exit == "killed" ? "ended with no exit code (its process was killed)"
                      : said.exit.empty()   ? std::string("exited")
                                            : "exited with status " + said.exit) +
                     (on ? "" : "; nexus released " + job.id) + ". " + how + " gives its output; do not start it again";
            break;
        case MachineSays::unknown:
            state += host + " has no record of it (it was collected more than a day ago, it never began, or it ran as another "
                     "login than you reach the machine as now)" + (on ? "" : "; nexus released " + job.id) +
                     "; check before starting it again";
            break;
    }
    for (auto it = mine.states.begin(); it != mine.states.end();) it = held(ai, it->first) ? std::next(it) : mine.states.erase(it);
    if (on) {
        mine.states[job.id] = std::move(state);
        return;
    }
    mine.ended.push_back(line_of(job, state));
    if (mine.ended.size() > kEndedKept) mine.ended.erase(mine.ended.begin());
}

std::shared_ptr<void> EngineOwnedLedger::ssh_job_call(const std::string& ai_name, const std::string& host,
                                                      const std::string& job_id) {
    const std::string key = call_key(ai_name, host, job_id);
    {
        std::lock_guard<std::mutex> lock(calls_->mu);
        calls_->open.insert(key);
    }
    return std::shared_ptr<void>(static_cast<void*>(nullptr), [calls = calls_, key](void*) {
        const std::int64_t now = calls->now();
        std::lock_guard<std::mutex> lock(calls->mu);
        const auto it = calls->open.find(key);
        if (it != calls->open.end()) calls->open.erase(it);
        for (auto e = calls->ended.begin(); e != calls->ended.end();) {
            e = now - e->second > kNoRecordBelievedAfterSeconds ? calls->ended.erase(e) : std::next(e);
        }
        calls->ended[key] = now;
    });
}

std::optional<std::int64_t> EngineOwnedLedger::call_ended(const std::string& ai_name, const std::string& host,
                                                          const std::string& job_id) const {
    const std::string key = call_key(ai_name, host, job_id);
    std::lock_guard<std::mutex> lock(calls_->mu);
    if (calls_->open.count(key) != 0) return std::nullopt;
    const auto it = calls_->ended.find(key);
    return it == calls_->ended.end() ? 0 : it->second;
}

bool JobSweeps::ask(const std::string& ai, const broker::ssh_job::SweepAsk& ask) {
    using broker::ssh_job::MachineAnswer;
    using broker::ssh_job::MachineSays;
    const std::weak_ptr<broker::ssh_job::JobSweeper> mine = sweepers_[ai];
    asked_at_[ai] = now_();
    // Whether the sweep took it: an answer that comes too late, or after a pause, is nobody's.
    const auto give = [mine, ticket = ask.ticket, now = now_](const MachineAnswer& said) {
        const auto s = mine.lock();
        return s && s->answer(ticket, said, now());
    };
    const std::optional<std::int64_t> ended = call_ended_ ? call_ended_(ai, ask.host, ask.job) : std::int64_t{0};
    if (!ended.has_value()) {
        give(MachineAnswer{MachineSays::running, {}});  // its own call says
        return true;
    }
    // Judged now, when the machine is asked: by its answer the job may have begun.
    bool believed = true;
    jobs::OwnedEntry job;
    for (const jobs::OwnedEntry& e : ledger_.list(ai)) {
        if (e.id == ask.own_id) job = e;
        if (e.id == ask.own_id) believed = now_() - std::max({e.declared_unix, *ended, started_}) >= believed_after_;
    }
    return ask_ && ask_(ai, ask.host, ask.job, [this, mine, ai, job, give, believed](const MachineAnswer& said) {
        const bool doubted = said.says == MachineSays::unknown && !believed;
        // Not when the AI took it off itself meanwhile. (With no sweeper left, neither may these sweeps be.)
        const bool had = !mine.expired() && !job.id.empty() && held(ai, job.id);
        if (give(doubted ? MachineAnswer{MachineSays::running, {}} : said) && had && !doubted) note(ai, job, said);
    });
}

broker::ssh_job::JobSweeper& JobSweeps::for_ai(const std::string& ai) {
    std::shared_ptr<broker::ssh_job::JobSweeper>& slot = sweepers_[ai];
    if (!slot) {
        slot = std::make_shared<broker::ssh_job::JobSweeper>(
            ledger_, ai, [this, ai](const broker::ssh_job::SweepAsk& one) { return ask(ai, one); });
    }
    return *slot;
}

void JobSweeps::tick() {
    using broker::ssh_job::SweepPhase;
    const std::int64_t now = now_();
    if (now < paused_until_) return;
    for (auto it = kicked_.begin(); it != kicked_.end();) {
        broker::ssh_job::JobSweeper& sweeper = for_ai(*it);
        if (sweeper.phase() == SweepPhase::asking && now - asked_at_[*it] < kAskMost) {
            ++it;
            continue;
        }
        it = kicked_.erase(it);
        sweeper.kick(now);
    }
    for (auto& [ai, sweeper] : sweepers_) (void)sweeper->tick(now);
}

void JobSweeps::pause(std::int64_t seconds) {
    paused_until_ = now_() + seconds;
    for (const auto& [ai, sweeper] : sweepers_) {
        if (sweeper->phase() != broker::ssh_job::SweepPhase::idle) kicked_.insert(ai);
    }
    sweepers_.clear();
}

const broker::ssh_job::JobSweeper* JobSweeps::sweeper(const std::string& ai) const {
    const auto it = sweepers_.find(ai);
    return it == sweepers_.end() ? nullptr : it->second.get();
}

}  // namespace nexus::app::engine
