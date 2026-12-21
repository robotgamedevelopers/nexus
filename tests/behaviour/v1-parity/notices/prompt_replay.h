#pragma once

#include "app/broker/json.h"
#include "app/bus/friend_prompt.h"

#include <cstdint>
#include <string>
#include <vector>

inline bool replay_prompt(const nexus::app::broker::JsonValue& scenario,
                          std::vector<nexus::app::broker::JsonValue>& results,
                          std::string& why) {
    using nexus::app::broker::JsonValue;
    using namespace nexus::app::bus;
    std::string op, text;
    scenario.get_string("op", op);
    scenario.get_string("text", text);
    std::vector<std::string> notes;
    if (const auto* input = scenario.find("notes")) {
        if (!input->is_array()) { why = "notes must be an array"; return false; }
        for (const auto& item : input->array_val) {
            if (!item.is_string()) { why = "expected a note string"; return false; }
            notes.push_back(item.string_val);
        }
    }

    if (op == "turn_prompt" || op == "conversation_entry") {
        const auto prompt = friend_turn_prompt(text, notes);
        results.push_back(JsonValue::make_string(op == "turn_prompt" ? prompt.body : prompt.display_body));
    } else if (op == "wake_message") {
        const auto wake = friend_wake_message(notes);
        auto result = JsonValue::make_object();
        result.set("sender", JsonValue::make_string(wake.sender));
        result.set("display_body", JsonValue::make_string(wake.display_body));
        result.set("body", JsonValue::make_string(wake.body));
        results.push_back(std::move(result));
    } else if (op == "rides_on") {
        std::string kind;
        bool running = false, refused = false;
        std::int64_t queued = 0;
        scenario.get_string("kind", kind);
        scenario.get_bool("turn_running", running);
        scenario.get_bool("commit_refused", refused);
        scenario.get_int("queued", queued);
        if ((kind != "person-prompt" && kind != "bus-message") || queued < 0) {
            why = "invalid turn kind or queue length";
            return false;
        }
        const bool rides = friend_notes_givable(kind == "person-prompt", text, running,
                                                static_cast<std::size_t>(queued));
        if (!rides || !refused) {
            results.push_back(JsonValue::make_bool(rides));
        } else {
            // Produce a real, immediately ready join notice and check its state after refusal.
            FriendNotes pending;
            FriendStatus recipient, newcomer;
            recipient.name = "bo";
            newcomer.name = "ada";
            pending.observe(1, {recipient}, {}, {});
            pending.observe(2, {recipient, newcomer}, {}, {});
            const auto ready = pending.ready(recipient.name, 2);
            if (ready.empty()) { why = "no join notice before refusal"; return false; }
            finish_friend_notes(pending, recipient.name, 2, ready, !refused);
            const bool kept = pending.ready(recipient.name, 2) == ready;
            finish_friend_notes(pending, recipient.name, 2, ready, true);
            if (!pending.ready(recipient.name, 2).empty()) {
                why = "accepted retry did not clear notices";
                return false;
            }
            results.push_back(JsonValue::make_string(kept ? "kept" : "lost"));
        }
    } else {
        why = "unknown prompt operation: " + op;
        return false;
    }
    return true;
}
