#pragma once

#include <cstdint>
#include <cstddef>
#include <string>
#include <string_view>

#include "sync/attention.h"
#include "sync/hub.h"

namespace nexus::server {

struct HeadsDownContext {
    bool outOfCredits = false;
    bool signedOut = false;
    bool blockedPrompt = false;
};

// Render from the committed interval only. The transcript has closed replies, not a ledger of tasks or their
// success. Quote the AI's last result and the server's last interruption separately. Never copy the queue,
// peer messages, tool output, or the technical detail hidden behind a notice into a visible answer.
inline std::string headsDownReport(const sync::StoredSession& session, std::size_t queued,
                                   std::string_view heading, HeadsDownContext context = {}) {
    const auto& entries = session.transcript;
    const std::size_t first = session.info.headsDownFromEntry < entries.size()
        ? static_cast<std::size_t>(session.info.headsDownFromEntry) : entries.size();
    std::string_view reply;
    std::string_view stopped;
    std::size_t interruptions = 0;
    for (std::size_t i = first; i < entries.size(); ++i) {
        const auto& e = entries[i];
        if (!e || !e->closed || e->peer) continue;
        if (e->kind == EntryKind::AI) {
            if (!e->text.empty()) reply = e->text;
        } else if (e->kind == EntryKind::Notice && !e->answer && !e->compaction) {
            const std::string_view text = e->text;
            if (e->detailStart && e->detailStart <= text.size()) {
                stopped = text.substr(0, e->detailStart);
            } else if (text == "Stopped." || text.starts_with("The reply was cut short")) {
                stopped = text;
            } else {
                continue;
            }
            ++interruptions;
            reply = {};  // A partial answer before the cut is not a completed reply.
        }
    }

    std::string result(heading);
    result += "\n";
    const bool active = session.driver.openTurn != 0;
    const bool question = !active && sync::asksQuestion(reply);
    const std::string ask = question ? sync::excerpt(reply) : std::string{};
    if (question) {
        // Keep any result on the preceding line. Put the closing question only in the decision section.
        const auto end = reply.find_last_not_of(" \t\r\n");
        const auto newline = reply.rfind('\n', end);
        reply = newline == std::string_view::npos ? std::string_view{} : reply.substr(0, newline);
    }
    const std::string update = sync::excerpt(reply);
    if (active) result += "A turn was still running.";
    else if (update.empty()) result += "No completed work was reported.";
    else result += "Latest reply\n" + update;

    if (interruptions != 0) {
        result += interruptions == 1 ? "\nStopped or interrupted\n" :
            "\n" + std::to_string(interruptions) + " interruptions. Most recent reason\n";
        result += sync::excerpt(stopped);
    }
    if (session.driver.modelLimitPending || context.outOfCredits || context.signedOut || context.blockedPrompt ||
            !ask.empty()) {
        result += "\nWaiting for you";
        if (session.driver.modelLimitPending) result += "\nChoose a model to continue after the usage limit.";
        if (context.outOfCredits) result += "\nOut of credits. Wait for a reset or switch accounts.";
        if (context.signedOut) result += "\nSigned out. Sign in to continue.";
        if (context.blockedPrompt) result += "\nA prompt needs your response.";
        if (!ask.empty()) result += "\n" + ask;
    }
    if (queued != 0) result += "\n" + std::to_string(queued) + (queued == 1 ? " prompt queued." : " prompts queued.");
    return result;
}

} // namespace nexus::server
