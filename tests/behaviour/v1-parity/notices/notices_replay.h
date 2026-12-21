#pragma once

#include "app/broker/json.h"
#include "app/bus/presence.h"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace notices_fixture {
using nexus::app::broker::JsonValue;
using namespace nexus::app::bus;

inline const JsonValue::Array& items(const JsonValue& value, const char* key) {
    static const JsonValue::Array empty;
    const auto* array = value.find(key);
    return array ? array->array_val : empty;
}

inline FriendStatus reading(const JsonValue& value) {
    FriendStatus status;
    value.get_string("name", status.name);
    value.get_string("state", status.state);
    value.get_string("goal", status.goal);
    value.get_string("model", status.model);
    value.get_string("effort", status.effort);
    value.get_string("harness", status.harness);
    value.get_string("account", status.account);
    value.get_string("offline", status.offline);
    value.get_bool("out_of_credits", status.out_of_credits);
    value.get_bool("off_duty", status.off_duty);
    value.get_bool("blocked", status.blocked);
    // The bus reports the children directly. Display pip counts do not drive friend notes.
    for (const auto& child : items(value, "children")) status.children.push_back(child.string_val);
    std::int64_t n = 0;
    if (value.get_int("reset_at", n)) status.reset_at = static_cast<std::uint64_t>(n);
    if (value.get_int("least_left", n)) status.least_left = static_cast<unsigned>(n);
    if (value.get_int("restarts_today", n)) status.restarts_today = static_cast<unsigned>(n);
    if (value.get_int("context_resets", n)) status.context_resets = static_cast<unsigned>(n);
    return status;
}

inline std::vector<Undelivered> messages(const JsonValue& step, const char* key) {
    std::vector<Undelivered> result;
    for (const auto& value : items(step, key)) {
        Undelivered msg;
        value.get_string("id", msg.id);
        value.get_string("sender", msg.sender);
        value.get_string("recipient", msg.recipient);
        result.push_back(msg);
    }
    return result;
}

inline bool kinds(const JsonValue& names, KindsOff& mask) {
    if (!names.is_array()) return false;
    for (const auto& name : names.array_val) {
        const auto kind = kind_named(name.string_val);
        if (!kind) return false;
        mask |= bit(*kind);
    }
    return true;
}

inline JsonValue strings(const std::vector<std::string>& values) {
    auto result = JsonValue::make_array();
    for (const auto& value : values) result.array_val.push_back(JsonValue::make_string(value));
    return result;
}
}  // namespace notices_fixture

// Replay gen_v1_notes_fixture.cpp inputs. Only the caller reads the expected results.
inline bool replay_notes(const nexus::app::broker::JsonValue& scenario,
                         std::vector<nexus::app::broker::JsonValue>& results, std::string& why) {
    using namespace notices_fixture;
    using namespace nexus::app::bus;
    FriendNotes notes;
    const auto& steps = items(scenario, "steps");
    why = "missing notes steps";
    if (steps.empty()) return false;
    for (const auto& step : steps) {
        std::string op, to;
        step.get_string("op", op);
        why = "invalid notes step " + op;
        std::int64_t timestamp = 0;
        if (op != "to_wake" && op != "turned_off" && !step.get_int("now", timestamp)) return false;
        const auto now = static_cast<std::uint64_t>(timestamp);
        if (op != "observe" && op != "to_wake" && !step.get_string("to", to)) return false;
        if (op == "observe") {
            std::vector<FriendStatus> ais;
            for (const auto& ai : items(step, "ais")) ais.push_back(reading(ai));
            std::map<std::string, KindsOff> off;
            if (const auto* settings = step.find("off")) {
                for (const auto& [ai, names] : settings->object_val)
                    if (!kinds(names, off[ai])) return false;
            }
            std::set<std::pair<std::string, std::string>> dependencies;
            for (const auto& pair : items(step, "relies_on")) {
                if (pair.array_val.size() != 2) return false;
                dependencies.emplace(pair.array_val[0].string_val, pair.array_val[1].string_val);
            }
            const auto relies = [&](const std::string& recipient, const std::string& about) {
                return dependencies.count({recipient, about}) != 0;
            };
            notes.observe(now, ais, messages(step, "stuck"), [&](const std::string& ai) { return off[ai]; },
                          messages(step, "landed"), relies);
        } else if (op == "ready") {
            results.push_back(strings(notes.ready(to, now)));
        } else if (op == "given") {
            notes.given(to, now);
        } else if (op == "to_wake") {
            std::set<std::string> working;
            for (const auto& name : items(step, "working")) working.insert(name.string_val);
            const auto busy = [&](const std::string& ai) { return working.count(ai) != 0; };
            results.push_back(strings(notes.to_wake(busy)));
        } else if (op == "turned_off") {
            KindsOff mask = 0;
            const auto* names = step.find("off");
            if (!names || !kinds(*names, mask)) return false;
            notes.turned_off(to, mask);
        } else if (op == "returned") {
            std::string sender;
            if (!step.get_string("sender", sender)) return false;
            notes.returned(now, sender, to);
        } else {
            return false;
        }
    }
    why.clear();
    return true;
}
