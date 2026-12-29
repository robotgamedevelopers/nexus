// Which of the windows on one store speaks for a sync client_id (ServerOptions::claim). Each window has a ServerSync of its
// own, and the durable record of an id's commands is one: with two of them answering for one id, a command could run
// twice. So one id has one window. A window that says an id another holds is that window come back (its id is a secret
// nobody else is told), and the one that had it is ended first. Core's own window is never ended by one from elsewhere.
//
// models/WindowClaim.tla is the model, bound by tests/window_claim_walk.cpp over the real ServerSyncs.
#pragma once

#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <string>

namespace nexus::app::sync {

class WindowClaims {
public:
    static constexpr std::uint64_t kOwnWindow = 0;     // core's own

    // `end` ends a window, its ServerSync with it, before the claim is granted.
    explicit WindowClaims(std::function<void(std::uint64_t window)> end) : end_(std::move(end)) {}

    bool claim(std::uint64_t window, const std::string& client_id) {
        const auto held = holder_.find(client_id);
        if (held != holder_.end() && held->second != window) {
            const std::uint64_t before = held->second;
            if (before == kOwnWindow) return false;
            end_(before);
        }
        holder_[client_id] = window;
        return true;
    }
    // The window has ended: whatever it held is free.
    void forget(std::uint64_t window) {
        for (auto it = holder_.begin(); it != holder_.end();) it = it->second == window ? holder_.erase(it) : std::next(it);
    }

private:
    std::function<void(std::uint64_t)> end_;
    std::map<std::string, std::uint64_t> holder_;
};

}  // namespace nexus::app::sync
