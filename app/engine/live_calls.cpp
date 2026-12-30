#include "app/engine/live_calls.h"

#include <cctype>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <utility>

namespace nexus::app::engine {

// A job dropped with its connection may let go of its call on its worker, so the list has a lock.
struct LiveCalls::State {
    static std::string key(std::string ai) {
        for (char& c : ai) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return ai;
    }
    std::uint64_t stops_of(const std::string& ai) const {
        const auto it = stops.find(key(ai));
        return it == stops.end() ? 0 : it->second;
    }
    std::map<std::string, std::uint64_t> stops;  // how often each AI was stopped
    std::function<void(const std::string&)> log;
    mutable std::mutex mu;
    std::map<std::uint64_t, Call> calls;
    // By connection, the last calls answered with something left running: a harness's cancel that crossed the answer is still
    // to come.
    static constexpr std::size_t kAnswered = 64;
    std::map<std::string, std::deque<Call>> answered;
};

LiveCalls::Listed::~Listed() {
    Call gone;  // let go of outside the lock
    std::lock_guard<std::mutex> lock(state_->mu);
    const auto it = state_->calls.find(id_);
    if (it == state_->calls.end()) return;
    if (it->second.keep) {
        it->second.dropped = true;  // settle
        return;
    }
    gone = std::move(it->second);
    state_->calls.erase(it);
}

bool LiveCalls::Listed::unread() const {
    std::lock_guard<std::mutex> lock(state_->mu);
    const auto it = state_->calls.find(id_);
    return it != state_->calls.end() && it->second.unread;
}

std::function<void()> LiveCalls::Listed::keeps(std::shared_ptr<std::atomic<bool>> may_run, std::function<void()> keep,
                                               std::string name) {
    std::lock_guard<std::mutex> lock(state_->mu);
    const auto it = state_->calls.find(id_);
    if (it == state_->calls.end()) return keep;
    // The state's own closures hold it weakly: it holds them.
    it->second.keep = [weak = std::weak_ptr<State>(state_), ai = it->second.ai, asked = it->second.stops, keep = std::move(keep),
                       name = std::move(name), said = std::make_shared<bool>(false)] {
        const auto state = weak.lock();
        std::function<void(const std::string&)> log;
        if (state) {
            std::lock_guard<std::mutex> now(state->mu);
            if (state->stops_of(ai) != asked) log = state->log;
        }
        if (!log) return keep();
        if (!std::exchange(*said, true)) log(name + " of " + ai + " runs on: its AI was stopped since, so it is on no ledger");
    };
    it->second.may_run = std::move(may_run);
    return it->second.keep;
}

void LiveCalls::Listed::answered(bool over) {
    std::lock_guard<std::mutex> lock(state_->mu);
    const auto it = state_->calls.find(id_);
    if (it == state_->calls.end()) return;
    if (it->second.keep && !over && !it->second.unread) {
        auto& last = state_->answered[it->second.connection];
        last.push_back(std::move(it->second));
        if (last.size() > State::kAnswered) last.pop_front();
    }
    state_->calls.erase(it);
}

void LiveCalls::Listed::set_job(std::uint64_t job) {
    std::lock_guard<std::mutex> lock(state_->mu);
    if (const auto it = state_->calls.find(id_); it != state_->calls.end()) it->second.job = job;
}

bool LiveCalls::Listed::by_message() const {
    std::lock_guard<std::mutex> lock(state_->mu);
    const auto it = state_->calls.find(id_);
    return it != state_->calls.end() && it->second.by_message;
}

LiveCalls::LiveCalls(AsyncJobCoordinator& jobs, Config config)
    : jobs_(jobs), config_(std::move(config)), state_(std::make_shared<State>()) {
    state_->log = config_.log ? config_.log : [](const std::string& line) { std::fprintf(stderr, "nexus-server: %s\n", line.c_str()); };
}

void LiveCalls::forget(const std::string& ai) {
    std::lock_guard<std::mutex> lock(state_->mu);
    ++state_->stops[State::key(ai)];
}

void LiveCalls::closed(const std::string& connection) {
    std::deque<Call> gone;  // let go of outside the lock
    std::lock_guard<std::mutex> lock(state_->mu);
    const auto it = state_->answered.find(connection);
    if (it == state_->answered.end()) return;
    gone = std::move(it->second);
    state_->answered.erase(it);
}

bool LiveCalls::message_waits(const broker::CallerContext& caller) const {
    return !caller.is_child && config_.message_waits && config_.message_waits(caller.session_id);
}

std::shared_ptr<LiveCalls::Listed> LiveCalls::put(const broker::CallerContext& caller) {
    Call c;
    c.connection = caller.connection;
    c.request = caller.request;
    c.ai = caller.ai_name;
    c.session = caller.session_id;
    c.harness_call = caller.harness_call;
    c.child = caller.is_child;
    c.turn = config_.open_turn ? config_.open_turn(caller.session_id) : 0;
    {
        std::lock_guard<std::mutex> lock(state_->mu);
        c.stops = state_->stops_of(c.ai);
    }
    // The next job of a call that stands here: it was asked in that one's turn.
    for (const auto& [id, before] : copy()) {
        (void)id;
        if (!c.request.empty() && before.connection == c.connection && before.request == c.request && before.ai == c.ai) {
            c.turn = before.turn;
            c.stops = before.stops;
        }
    }
    const std::uint64_t id = ++next_;
    {
        std::lock_guard<std::mutex> lock(state_->mu);
        state_->calls[id] = std::move(c);
    }
    return std::make_shared<Listed>(state_, id);
}

std::vector<std::pair<std::uint64_t, LiveCalls::Call>> LiveCalls::copy() const {
    std::lock_guard<std::mutex> lock(state_->mu);
    std::vector<std::pair<std::uint64_t, Call>> out;
    for (const auto& entry : state_->calls) {
        if (!entry.second.dropped) out.push_back(entry);
    }
    return out;
}

bool LiveCalls::end(const std::string& session) {
    std::vector<std::pair<std::uint64_t, Call>> beside, ends;
    const std::uint64_t turn = config_.open_turn ? config_.open_turn(session) : 0;
    for (auto& entry : copy()) {
        const Call& c = entry.second;
        if (c.session != session) continue;
        if (c.child) {
            if (c.turn == turn) beside.push_back(std::move(entry));
        } else if (!config_.own || config_.own(c)) {
            ends.push_back(std::move(entry));
        }
    }
    if (ends.empty()) return false;
    ends.insert(ends.end(), std::make_move_iterator(beside.begin()), std::make_move_iterator(beside.end()));
    bool ended = false;
    for (const auto& [id, c] : ends) {
        if (!jobs_.cancel_job(c.job)) continue;  // it ended by itself: its own answer is on its way
        ended = ended || !c.child;
        std::lock_guard<std::mutex> lock(state_->mu);
        if (const auto it = state_->calls.find(id); it != state_->calls.end()) it->second.by_message = true;
    }
    return ended;
}

void LiveCalls::settle() {
    std::vector<Call> gone;
    {
        std::lock_guard<std::mutex> lock(state_->mu);
        for (auto it = state_->calls.begin(); it != state_->calls.end();) {
            if (!it->second.dropped) {
                ++it;
                continue;
            }
            gone.push_back(std::move(it->second));
            it = state_->calls.erase(it);
        }
    }
    for (const Call& c : gone) {
        if (c.may_run->load()) c.keep();
    }
}

void LiveCalls::look() {
    settle();
    std::set<std::string> sessions;
    for (const auto& [id, c] : copy()) {
        (void)id;
        if (!c.child) sessions.insert(c.session);
    }
    for (const std::string& session : sessions) {
        if (config_.message_waits && config_.message_waits(session)) (void)end(session);
    }
}

void LiveCalls::give_up(const broker::CallerContext& caller, const std::string& request) {
    for (const auto& [id, c] : copy()) {
        if (c.connection == caller.connection && c.request == request && c.ai == caller.ai_name) {
            {
                std::lock_guard<std::mutex> lock(state_->mu);
                if (const auto it = state_->calls.find(id); it != state_->calls.end()) it->second.unread = true;
            }
            (void)jobs_.cancel_job(c.job);
            return;
        }
    }
    std::function<void()> keep;
    {
        std::lock_guard<std::mutex> lock(state_->mu);
        if (const auto last = state_->answered.find(caller.connection); last != state_->answered.end()) {
            for (auto it = last->second.begin(); it != last->second.end(); ++it) {
                if (it->request != request || it->ai != caller.ai_name) continue;
                if (it->may_run->load()) keep = std::move(it->keep);
                last->second.erase(it);
                break;
            }
        }
    }
    if (keep) keep();
}

std::size_t LiveCalls::size() const {
    return copy().size();
}

}  // namespace nexus::app::engine
