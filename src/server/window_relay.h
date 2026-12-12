// Window-local preference calls. The server loop and in-memory walk share these
// operations. Link ownership comes from the action's connection, never its JSON.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "server/ui_call.h"
#include "server/window_call.h"
#include "sync/actions.h"

namespace nexus::server {

template<class Links>
std::string beginUi(Links& links, std::uint64_t& nextCall, std::uint64_t now, std::uint64_t session,
                    pid_t pid, std::uint64_t window, const std::string& ai, const driver::House& h,
                    const std::string& time) {
    for (auto& link : links) {
        if (!window || link.id != window) continue;
        if (!link.takesCalls) return "The requesting window does not support preference calls.";
        std::string request;
        std::optional<ClientPromotion> promotion;
        if (h.verb == "promote") {
            if (!link.takesTemplate) return "The requesting window does not take client templates.";
            auto step = promotion.emplace().start(h.who, h.key, h.value);
            if (!step.error.empty()) return step.error;
            request = std::move(step.request);
        } else if (auto why = uiRequest(ai, h, time, &request); !why.empty()) return why;
        if (request.size() > sync::kMaxClientCallBytes) return "Window preference request exceeds 128 KiB.";
        if (!link.call.begin(nextCall++, now, std::move(request), {session, pid, h.turn, h.nonce}))
            return "A preference request is already pending for this window. Wait for its answer.";
        link.call.promotion = std::move(promotion);
        return {};
    }
    return "No single connected window opened this turn. Send a fresh prompt from the window to change.";
}

// A matching export can publish and issue one fresh call on the very same link.
// Timeouts, disconnects and oversized replies only finish the outstanding call.
struct PromotionRoute {
    std::uint64_t& nextCall;
    std::uint64_t now;
    ClientPromotion::Publish publish;
};

template<class Link, class Finish>
bool endUi(Link& link, const std::string& answer, const std::string& error, Finish&& finish,
           const PromotionRoute* route = nullptr) {
    if (!link.call.id) return false;
    const auto target = link.call.target;
    auto promotion = std::move(link.call.promotion);
    link.call = {};
    const auto where = link.client.empty() ? "the requesting client" : link.client;
    if (promotion) {
        auto step = route && error.empty() ? promotion->reply(answer, route->publish) : promotion->lost();
        if (route && !step.request.empty()) {
            if (step.request.size() <= sync::kMaxClientCallBytes &&
                link.call.begin(route->nextCall++, route->now, std::move(step.request), target)) {
                link.call.promotion = std::move(promotion);
                return true;
            }
            step = promotion->lost();
        }
        if (!step.receipt.empty()) step.receipt = where + ". " + step.receipt;
        finish(target, driver::BusResult{target.nonce, step.receipt, step.error});
        return true;
    }
    const auto result = error.empty() ? uiAnswer(target.nonce, where, answer)
                                      : driver::BusResult{target.nonce, {}, error};
    finish(target, result);
    return true;
}

template<class Link, class Finish>
bool receiveUi(Link& link, const sync::Action& a, Finish&& finish, const PromotionRoute* route = nullptr) {
    if (a.kind != sync::ActionKind::ClientReply || !link.call.matches(a.request)) return false;
    if (a.text.size() > sync::kMaxClientCallBytes)
        return endUi(link, {}, "The window preference reply exceeds 128 KiB.", finish);
    return endUi(link, a.text, {}, finish, route);
}

template<class Link, class Finish>
bool expireUi(Link& link, std::uint64_t now, Finish&& finish) {
    return link.call.expired(now) &&
        endUi(link, {}, "Window preference reply timed out. Check the current settings before retrying.", finish);
}

template<class Link>
void publishUi(const Link& link, sync::Sessions& state) {
    if (link.call.id) state.setClientCall(link.call.id, link.call.body);
}

// The driver associates a link only with a directly submitted prompt, and
// clears the transient input immediately, including on a refused submission.
template<class Link, class Hub, class Drivers>
bool applyFromWindow(const Link& link, const sync::Action& action, Hub& hub, Drivers& drivers, std::string* why) {
    if (action.kind == sync::ActionKind::Send) drivers.windowSend(action.session, link.id);
    const bool accepted = hub.apply(action, why, link.client);
    drivers.windowSend(0, 0);
    return accepted;
}

} // namespace nexus::server
