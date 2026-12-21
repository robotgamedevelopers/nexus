// nexus application, layer A7: the timed-message MCP surface (see timer_tools.h).
#include "app/broker/timer_tools.h"

#include <set>
#include <string_view>

namespace nexus::app::broker {
namespace {

constexpr const char* kTimerSendKeys[] = {"at", "in", "every", "key"};

BrokerInfraResult answer(bool ok, bool refused, std::string action, std::string cap, const CallerContext& caller,
                         std::string text) {
    BrokerInfraResult r;
    r.ok = ok;
    r.refused = refused;
    r.text = std::move(text);
    r.capability = std::move(cap);
    r.target = "bus.timers";
    r.action = std::move(action);
    r.domain = caller.access_domain();
    return r;
}

BrokerInfraResult refuse(std::string action, std::string cap, const CallerContext& caller, std::string why) {
    return answer(false, true, std::move(action), std::move(cap), caller, std::move(why));
}

// Arguments outside `allowed` are refused by name; caller identity keys never name who acts.
bool only_keys(const JsonValue& args, const std::set<std::string_view>& allowed, std::string& why) {
    static const std::set<std::string_view> kSpoof = {
        "as", "from", "ai", "ai_name", "caller", "caller_ai", "account", "owner", "is_admin", "admin", "session_id",
        "author", "author_ai", "from_session",
    };
    if (!args.is_object()) {
        why = "arguments must be a JSON object";
        return false;
    }
    for (const auto& kv : args.object_val) {
        if (kSpoof.count(kv.first)) {
            why = "REFUSED: '" + kv.first + "' cannot be given; who sets a timed message is bound by the session";
            return false;
        }
        if (!allowed.count(kv.first)) {
            why = "unknown argument key '" + kv.first + "'";
            return false;
        }
    }
    return true;
}

bool optional_string(const JsonValue& args, std::string_view key, std::string& out, std::string& why) {
    const JsonValue* v = args.find(key);
    if (v == nullptr || v->is_null()) return true;
    if (!v->is_string()) {
        why = std::string(key) + " must be a string";
        return false;
    }
    out = v->string_val;
    return true;
}

bool has_nul(std::string_view s) { return s.find('\0') != std::string_view::npos; }

BrokerInfraResult from_port(const TimerAnswer& a, std::string action, std::string cap, const CallerContext& caller) {
    return answer(a.ok, !a.ok && a.refused, std::move(action), std::move(cap), caller, a.text);
}

}  // namespace

bool is_timer_send(const JsonValue& args) {
    if (!args.is_object()) return false;
    for (const char* k : kTimerSendKeys) {
        // Invalid scheduling fields must never turn a delayed send into an immediate one.
        if (args.find(k) != nullptr) return true;
    }
    return false;
}

bool is_timer_status(const JsonValue& args) {
    std::string action;
    return args.is_object() && args.get_string("action", action) && (action == "scheduled" || action == "cancel");
}

BrokerInfraResult handle_timer_send(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                    TimerPort* port) {
    const std::string cap = "bus.timer.schedule";
    std::string why;
    if (!only_keys(args, {"to", "subject", "body", "at", "in", "every", "key", "re", "reply_to"}, why)) {
        return refuse("schedule", cap, caller, why);
    }
    for (const char* key : kTimerSendKeys) {
        const JsonValue* value = args.find(key);
        if (value && (!value->is_string() || value->string_val.empty())) {
            return refuse("schedule", cap, caller, std::string(key) + " must be a non-empty string");
        }
    }
    // v1 Drivers::postWake: a timed message is not a reply, and goes to one AI.
    if (args.find("re") != nullptr || args.find("reply_to") != nullptr) {
        return refuse("schedule", cap, caller, "A timed message is not a reply; send it without reply_to.");
    }
    TimerScheduleCall call;
    call.ai = caller.ai_name;
    call.session_id = caller.session_id;
    const JsonValue* to = args.find("to");
    if (to != nullptr && to->is_array()) {
        if (to->array_val.size() != 1 || !to->array_val[0].is_string()) {
            return refuse("schedule", cap, caller,
                          "A timed message goes to yourself or to one AI of this nexus; give one `to`.");
        }
        call.to = to->array_val[0].string_val;
    } else if (!optional_string(args, "to", call.to, why)) {
        return refuse("schedule", cap, caller, why);
    }
    if (!optional_string(args, "subject", call.subject, why) || !optional_string(args, "body", call.body, why) ||
        !optional_string(args, "at", call.at, why) || !optional_string(args, "in", call.in, why) ||
        !optional_string(args, "every", call.every, why) || !optional_string(args, "key", call.key, why)) {
        return refuse("schedule", cap, caller, why);
    }
    for (const std::string* s : {&call.to, &call.subject, &call.body, &call.at, &call.in, &call.every, &call.key}) {
        if (has_nul(*s)) return refuse("schedule", cap, caller, "arguments must not contain NUL");
    }
    // The v1 MCP driver catches Unicode line and paragraph separators before dispatch.
    if (call.subject.find("\xe2\x80\xa8") != std::string::npos ||
        call.subject.find("\xe2\x80\xa9") != std::string::npos) {
        return refuse("schedule", cap, caller, "A subject is one line, with no control characters.");
    }
    if (call.subject.empty() || call.subject.find('\n') != std::string::npos ||
        call.subject.find('\r') != std::string::npos) {
        return refuse("schedule", cap, caller, "Give a single-line subject.");
    }
    if (call.to.empty()) call.to = caller.ai_name;

    PolicyQuery pq{caller, "nexus_bus_send", "schedule", call.to, true, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) return refuse("schedule", dec.capability.empty() ? cap : dec.capability, caller, dec.reason);
    if (port == nullptr) {
        return refuse("schedule", cap, caller, "This nexus server keeps no timed messages (no bus is attached).");
    }
    return from_port(port->schedule(call), "schedule", cap, caller);
}

BrokerInfraResult handle_timer_status(const CallerContext& caller, const JsonValue& args,
                                      const PolicyEvaluator& policy, TimerPort* port) {
    std::string why;
    std::string action;
    args.get_string("action", action);
    const std::string cap = "bus.timer." + action;
    if (action != "scheduled" && action != "cancel") {
        return refuse(action, cap, caller, "Expected scheduled or cancel.");
    }
    if (!only_keys(args, {"action", "id"}, why)) return refuse(action, cap, caller, why);
    std::string id;
    if (!optional_string(args, "id", id, why)) return refuse(action, cap, caller, why);
    if (action == "cancel" && (id.empty() || has_nul(id) || id.size() > 256)) {
        return refuse(action, cap, caller, "cancel takes the id of a timed message (nexus_bus_status scheduled lists them).");
    }
    PolicyQuery pq{caller, "nexus_bus_status", action, id, action == "cancel", args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) return refuse(action, dec.capability.empty() ? cap : dec.capability, caller, dec.reason);
    if (port == nullptr) {
        return refuse(action, cap, caller, "This nexus server keeps no timed messages (no bus is attached).");
    }
    if (action == "scheduled") return from_port(port->scheduled(caller.ai_name, caller.session_id), action, cap, caller);
    return from_port(port->cancel(caller.ai_name, id), action, cap, caller);
}

}  // namespace nexus::app::broker
