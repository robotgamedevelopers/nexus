// The window and authorization completions both run on the main queue. One permission check covers every
// notice that arrives before its answer, even if the person reads the first one meanwhile. See IosNotifications.tla.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <utility>

namespace nexus {
class IosNotifications {
public:
    struct Notice {
        std::string title;  // No transcript or error text on the lock screen.
        bool sound;
        bool whenActive;
    };
    enum class Check { pending, request, settings };

    Check post(std::uint64_t session, Notice notice) {
        waiting_.insert_or_assign(session, std::move(notice));
        if (checking_) return Check::pending;
        checking_ = true;
        return std::exchange(asked_, true) ? Check::settings : Check::request;
    }

    void withdraw(std::uint64_t session) { waiting_.erase(session); }

    template<class Deliver>
    void complete(bool granted, Deliver deliver) {
        checking_ = false;
        auto batch = std::exchange(waiting_, {});
        if (granted)
            for (const auto& [session, notice] : batch) deliver(session, notice);
    }

private:
    bool asked_ = false;
    bool checking_ = false;
    std::map<std::uint64_t, Notice> waiting_;
};
} // namespace nexus
