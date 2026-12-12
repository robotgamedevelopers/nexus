// One client-config operation in progress per window. The link polls the work alongside the
// session so a hidden window answers too, without waiting for a frame or a disk write.
#pragma once

#include <chrono>
#include <functional>
#include <future>
#include <optional>
#include <string>
#include <utility>

#include "sync/actions.h"

namespace nexus::link {

class ClientCalls {
public:
    using Start = std::function<std::future<std::string>(const std::string&)>;

    // A new session has its own call numbers. Keep any worker until it finishes so no two
    // writes race, but discard its result even if the new session reuses the same number.
    void connected() {
        last_ = 0;
        running_ = 0;
    }

    std::optional<sync::Action> step(std::uint64_t id, const std::string& request, const Start& start) {
        if (!start) return {};
        constexpr char failed[] = R"({"ok":false,"why":"The window could not complete the settings request."})";
        if (work_.valid()) {
            if (id != running_) running_ = 0;   // withdrawn, expired or superseded
            if (work_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return {};
            std::string result;
            try {
                result = work_.get();
            } catch (...) {
                result = R"({"ok":false,"unknown":true,"why":"The window could not return a settings receipt."})";
            }
            if (running_) {
                if (result.size() > sync::kMaxClientCallBytes)
                    result = R"({"ok":false,"unknown":true,"why":"The settings reply is too large."})";
                return reply(running_, std::move(result));
            }
        }
        if (id <= last_) return {};
        last_ = id;
        if (request.size() > sync::kMaxClientCallBytes)
            return reply(id, R"({"ok":false,"why":"The settings request is too large."})");
        try {
            work_ = start(request);
        } catch (...) {
            return reply(id, failed);
        }
        if (!work_.valid()) return reply(id, failed);
        running_ = id;
        return {};
    }

private:
    static sync::Action reply(std::uint64_t id, std::string result) {
        sync::Action action;
        action.kind = sync::ActionKind::ClientReply;
        action.request = id;
        action.text = std::move(result);
        return action;
    }

    std::uint64_t last_ = 0;
    std::uint64_t running_ = 0;
    std::future<std::string> work_;
};

} // namespace nexus::link
