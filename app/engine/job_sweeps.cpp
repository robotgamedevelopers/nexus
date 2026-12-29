// The sweeps of the AIs' jobs on other machines (see job_sweeps.h).
#include "app/engine/job_sweeps.h"

#include "app/bus/presence.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace nexus::app::engine {

namespace {

std::string utc_seconds(std::int64_t unix_seconds) {
    return bus::utc_time(static_cast<std::uint64_t>(unix_seconds < 0 ? 0 : unix_seconds) * 1000ULL);
}

// v1 ledger.cpp's, and broker_tools.py UNSEEN.
constexpr const char* kUnseen = "Its state now: unknown to nexus, which cannot see it; check it before starting it again";

std::string line_of(const jobs::OwnedEntry& e, const std::string& state) {
    std::string line = e.id + ": " + e.what + " (declared " + utc_seconds(e.declared_unix);
    if (e.until_unix != 0) line += (e.past_until ? ", past its until time " : ", until ") + utc_seconds(e.until_unix);
    return line + "). To stop: " + (e.how_to_stop.empty() ? std::string("not given") : e.how_to_stop) + ". " +
           (state.empty() ? std::string(kUnseen) : state);
}

// C++17 has no std::erase_if.
template <class Lines, class Of>
bool drop_lines(Lines& lines, const Of& of) {
    const auto from = std::remove_if(lines.begin(), lines.end(), of);
    const bool any = from != lines.end();
    lines.erase(from, lines.end());
    return any;
}

}  // namespace

std::vector<std::string> left_running_lines(const jobs::OwnedLedger& ledger, const std::string& ai,
                                            const std::map<std::string, std::string>& states) {
    std::vector<std::string> out;
    std::vector<jobs::OwnedEntry> held = ledger.list(ai);
    // Oldest first, as v1: a store gives its rows by the text of their keys, own-10 before own-2.
    std::stable_sort(held.begin(), held.end(), [](const jobs::OwnedEntry& a, const jobs::OwnedEntry& b) {
        return a.id.size() != b.id.size() ? a.id.size() < b.id.size() : a.id < b.id;
    });
    for (const jobs::OwnedEntry& e : held) {
        const auto said = states.find(e.id);
        out.push_back(line_of(e, said == states.end() ? std::string() : said->second));
    }
    return out;
}

std::vector<std::string> JobSweeps::lines(const std::string& ai) const {
    const auto it = said_.find(ai);
    if (it == said_.end()) return left_running_lines(ledger_, ai);
    std::vector<std::string> out = left_running_lines(ledger_, ai, it->second.states);
    for (const std::string& line : it->second.ended) {
        if (!held(ai, line.substr(0, line.find(':')))) out.push_back(line);
    }
    return out;
}

void JobSweeps::told(const std::string& ai, const std::vector<std::string>& lines) {
    const auto it = said_.find(ai);
    if (it == said_.end()) return;
    if (drop_lines(it->second.ended, [&lines](const std::string& e) {
            return std::find(lines.begin(), lines.end(), e) != lines.end();
        })) {
        keep(ai);
    }
}

bool JobSweeps::held(const std::string& ai, const std::string& own_id) const {
    for (const jobs::OwnedEntry& e : ledger_.list(ai)) {
        if (e.id == own_id) return true;
    }
    return false;
}

std::string JobSweeps::state_of(const jobs::OwnedEntry& job, const broker::ssh_job::MachineAnswer& said, bool off,
                                bool opens) {
    using broker::ssh_job::MachineSays;
    const std::string& host = job.ssh_host;
    const std::string how = "nexus_ssh action wait, host " + host + ", job " + job.ssh_job;
    const std::string released = off ? "; nexus released " + job.id : std::string();
    const std::string asked = opens ? "Its state now, asked of " + host + " as this turn began: "
                                    : "Its state when nexus last asked " + host + ": ";
    switch (said.says) {
        case MachineSays::running:
            return asked + "still running there. Wait for it with " + how + "; do not start it again";
        case MachineSays::exited:
            return asked + (said.exit == "killed" ? "ended with no exit code (its process was killed)"
                            : said.exit.empty()   ? std::string("exited")
                                                  : "exited with status " + said.exit) +
                   released + ". " + how + " gives its output; do not start it again";
        case MachineSays::unknown:
            return asked + host + " has no record of it (it was collected more than a day ago, or it ran as another login than "
                   "you reach the machine as now)" + released + "; check before starting it again";
        case MachineSays::unreached: break;
    }
    return std::string(kUnseen) + " (" + host + " did not answer when nexus " + (opens ? "asked as this turn began)" : "last asked)");
}

bool JobSweeps::ask(const std::string& ai, const broker::ssh_job::SweepAsk& ask) {
    using broker::ssh_job::MachineAnswer;
    const std::weak_ptr<broker::ssh_job::JobSweeper> mine = sweepers_[ai];
    asked_at_[ai] = now_();
    jobs::OwnedEntry job;
    for (const jobs::OwnedEntry& e : ledger_.list(ai)) {
        if (e.id == ask.own_id) job = e;
    }
    return ask_ && ask_(ai, ask.host, ask.job, [this, mine, ai, job, ticket = ask.ticket](const MachineAnswer& said) {
        const auto sweeper = mine.lock();  // none after a pause, or once these sweeps are gone
        if (!sweeper) return;
        // Too late to be taken, or the AI took the job off itself meanwhile: there is nothing to tell.
        if (!sweeper->asking().has_value() || sweeper->asking()->ticket != ticket || !held(ai, job.id)) {
            (void)sweeper->answer(ticket, said, now_());
            return;
        }
        Said& told = said_[ai];
        const bool opens = std::any_of(waits_.begin(), waits_.end(),
                                       [&](const auto& w) { return w.second.ai == ai && still_waits(w.second); });
        if (broker::ssh_job::done_with(said.says)) {
            // Kept before the job goes, so that a server that dies between the two tells it still (lines() leaves it out
            // while the job is there, and the next sweep's answer takes its place).
            const std::string id = job.id + ": ";
            (void)drop_lines(told.ended, [&id](const std::string& l) { return l.rfind(id, 0) == 0; });
            told.ended.push_back(line_of(job, state_of(job, said, true, opens)));
            if (told.ended.size() > kEndedKept) told.ended.erase(told.ended.begin());
            keep(ai);
        }
        (void)sweeper->answer(ticket, said, now_());
        for (auto s = told.states.begin(); s != told.states.end();) s = held(ai, s->first) ? std::next(s) : told.states.erase(s);
        if (held(ai, job.id)) told.states[job.id] = state_of(job, said, false, opens);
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
        ++sweeps_begun_[*it];
        it = kicked_.erase(it);
        sweeper.kick(now);
    }
    for (auto& [ai, sweeper] : sweepers_) (void)sweeper->tick(now);
}

bool JobSweeps::still_waits(const TurnWait& wait) const {
    if (now_() - wait.since >= kTurnWaitsMost) return false;
    const auto begun = sweeps_begun_.find(wait.ai);
    if (begun == sweeps_begun_.end() || begun->second < wait.sweep) return true;
    const auto* asks = sweeper(wait.ai);
    return asks != nullptr && asks->phase() == broker::ssh_job::SweepPhase::asking;
}

bool JobSweeps::turn_waits(const std::string& ai, const std::string& session) {
    const std::vector<jobs::OwnedEntry> on = ledger_.list(ai);
    const std::int64_t now = now_();
    if (now < paused_until_ || std::none_of(on.begin(), on.end(), [](const jobs::OwnedEntry& e) { return !e.ssh_job.empty(); })) {
        return false;
    }
    const auto it = waits_.find(session);
    // What was said for a turn that then did not open is old after twice the wait.
    if (it != waits_.end() && now - it->second.since < 2 * kTurnWaitsMost) return still_waits(it->second);
    waits_[session] = TurnWait{ai, now, sweeps_begun_[ai] + 1};
    said_[ai].states.clear();  // what was said before is not what is true as this turn begins
    turn_edge(ai);
    return true;
}

void JobSweeps::forget(const std::string& ai) {
    if (const auto it = said_.find(ai); it != said_.end()) {
        it->second = {};
        keep(ai);
    }
    for (auto w = waits_.begin(); w != waits_.end();) w = w->second.ai == ai ? waits_.erase(w) : std::next(w);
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
