#pragma once

#include "app/bus/addressing.h"

inline void day_mail(nexus::app::engine::UnifiedServerEngine &s, const std::string &from, const std::string &to,
                     const std::string &token) {
    namespace bus = nexus::app::bus;
    const auto sender = bus::resolve_target(s.bus().snapshot(), from);
    nexus::app::test::require(sender.kind == bus::ResolvedTarget::Kind::Session, "day_mail requires a live sender session");
    bus::SendRequest request;
    request.from_session = sender.session_id;
    request.to = to;
    request.subject = "Ordinary-day peer mail";
    request.body = token;
    const auto receipt = s.bus().send(request);
    if (!receipt.status.ok)
        throw std::runtime_error("day_mail failed: " + receipt.status.message);
    nexus::app::test::require(!receipt.message_id.empty(), "day_mail did not return a message ID");
}

// Advance the fixture clock by at least one second, then tick the bus to fire it.
inline void day_timer(nexus::app::engine::UnifiedServerEngine &s, std::uint64_t sid, const std::string &token) {
    nexus::app::test::require(sid != 0, "day_timer requires a live author session");
    nexus::app::bus::ScheduleRequest request;
    request.from_session = sid;
    request.subject = "Ordinary-day self wake";
    request.body = token;
    request.in = "1s";
    const auto receipt = s.bus().schedule(request);
    if (!receipt.status.ok)
        throw std::runtime_error("day_timer failed: " + receipt.status.message);
}

inline std::string day_mail_status(nexus::app::engine::UnifiedServerEngine &s, const std::string &token) {
    const auto state = s.bus().snapshot();
    const nexus::app::bus::BusMessage *match = nullptr;
    for (const auto &message : state.messages) {
        if (message.from_timer || message.subject != "Ordinary-day peer mail" || message.body != token)
            continue;
        nexus::app::test::require(match == nullptr, "day_mail_status requires a unique mail token");
        match = &message;
    }
    return match ? s.bus().delivery_status(match->from_ai, match->id) : std::string{};
}
