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

std::vector<std::string> left_running_lines(const jobs::OwnedLedger& ledger, const std::string& ai) {
    std::vector<std::string> out;
    for (const jobs::OwnedEntry& e : ledger.list(ai)) {
        std::string line = e.id + ": " + e.what + " (declared " + utc_seconds(e.declared_unix);
        if (e.until_unix != 0) line += (e.past_until ? ", past its until time " : ", until ") + utc_seconds(e.until_unix);
        line += "). To stop: " + (e.how_to_stop.empty() ? std::string("not given") : e.how_to_stop) +
                ". Its state now: unknown to nexus, which cannot see it; check it before starting it again";
        out.push_back(std::move(line));
    }
    return out;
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
    const auto give = [mine, ticket = ask.ticket, now = now_](const MachineAnswer& said) {
        if (const auto s = mine.lock()) (void)s->answer(ticket, said, now());
    };
    const std::optional<std::int64_t> ended = call_ended_ ? call_ended_(ai, ask.host, ask.job) : std::int64_t{0};
    if (!ended.has_value()) {
        give(MachineAnswer{MachineSays::running, {}});  // its own call says
        return true;
    }
    // Judged now, when the machine is asked: by its answer the job may have begun.
    bool believed = true;
    for (const jobs::OwnedEntry& e : ledger_.list(ai)) {
        if (e.id == ask.own_id) believed = now_() - std::max({e.declared_unix, *ended, started_}) >= believed_after_;
    }
    return ask_ && ask_(ai, ask.host, ask.job, [give, believed](const MachineAnswer& said) {
        give(said.says == MachineSays::unknown && !believed ? MachineAnswer{MachineSays::running, {}} : said);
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
        broker::ssh_job::JobSweeper& sweeper = for_ai(it->first);
        if (sweeper.phase() == SweepPhase::asking && now - it->second < kAskMost) {
            ++it;
            continue;
        }
        it = kicked_.erase(it);
        sweeper.kick(now);
    }
    for (auto& [ai, sweeper] : sweepers_) (void)sweeper->tick(now);
}

void JobSweeps::pause(std::int64_t seconds) {
    const std::int64_t now = now_();
    paused_until_ = now + seconds;
    for (const auto& [ai, sweeper] : sweepers_) {
        if (sweeper->phase() != broker::ssh_job::SweepPhase::idle) (void)kicked_.try_emplace(ai, now);
    }
    sweepers_.clear();
}

const broker::ssh_job::JobSweeper* JobSweeps::sweeper(const std::string& ai) const {
    const auto it = sweepers_.find(ai);
    return it == sweepers_.end() ? nullptr : it->second.get();
}

}  // namespace nexus::app::engine
