#include "app/engine/live_calls.h"

#include <map>
#include <mutex>
#include <set>
#include <utility>

namespace nexus::app::engine {

// A job dropped with its connection may let go of its call on its worker, so the list has a lock.
struct LiveCalls::State {
    mutable std::mutex mu;
    std::map<std::uint64_t, Call> calls;
};

LiveCalls::Listed::~Listed() {
    std::lock_guard<std::mutex> lock(state_->mu);
    state_->calls.erase(id_);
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
    : jobs_(jobs), config_(std::move(config)), state_(std::make_shared<State>()) {}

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
    const std::uint64_t id = ++next_;
    {
        std::lock_guard<std::mutex> lock(state_->mu);
        state_->calls[id] = std::move(c);
    }
    return std::make_shared<Listed>(state_, id);
}

std::vector<std::pair<std::uint64_t, LiveCalls::Call>> LiveCalls::copy() const {
    std::lock_guard<std::mutex> lock(state_->mu);
    return {state_->calls.begin(), state_->calls.end()};
}

bool LiveCalls::end(const std::string& session) {
    std::vector<std::pair<std::uint64_t, Call>> beside, ends;
    const std::uint64_t turn = config_.open_turn ? config_.open_turn(session) : 0;
    for (auto& entry : copy()) {
        const Call& c = entry.second;
        if (c.session != session) continue;
        if (c.child) {
            if (c.turn == turn) beside.push_back(std::move(entry));
        } else if (!config_.own || config_.own(session, c.harness_call, c.turn)) {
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

void LiveCalls::look() {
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
        (void)id;
        if (c.connection == caller.connection && c.request == request && c.ai == caller.ai_name) {
            (void)jobs_.cancel_job(c.job);
            return;
        }
    }
}

std::size_t LiveCalls::size() const {
    std::lock_guard<std::mutex> lock(state_->mu);
    return state_->calls.size();
}

}  // namespace nexus::app::engine
