// One in-flight UI request on one live connection. The reply's action number is
// acknowledged as usual. Neither the body nor its answer enters the session store.
#pragma once

#include <cstdint>
#include <optional>
#include "server/client_promotion.h"
#include <string>
#include <utility>
#include <sys/types.h>

namespace nexus::server {

struct WindowCall {
    struct Target {
        std::uint64_t session;
        pid_t pid;
        std::uint64_t turn;
        std::string nonce;
    };
    Target target{};
    std::uint64_t id = 0;
    std::uint64_t started = 0;
    std::string body;
    std::optional<ClientPromotion> promotion{};

    bool begin(std::uint64_t number, std::uint64_t now, std::string request, Target to) {
        if (id || !number || request.empty()) return false;
        target = std::move(to);
        id = number;
        started = now;
        body = std::move(request);
        return true;
    }
    bool matches(std::uint64_t reply) const { return id && id == reply; }
    bool expired(std::uint64_t now) const { return id && now >= started && now - started >= 15000; }
};

} // namespace nexus::server
