// nexus application, layer A7: v1 argument checks for nexus_bus_send and nexus_bus_status
// (drivers/rpc/nexus_rpc/bus_tool.py native_message, status_line, status_query). No bus types: the host answers.
#include "app/broker/bus_mcp.h"

#include <cstdint>
#include <set>
#include <string_view>

namespace nexus::app::broker {
namespace {

BrokerInfraResult answer(const CallerContext& caller, bool ok, const std::string& text, const std::string& capability,
                         const std::string& target, const std::string& action) {
    return BrokerInfraResult{ok, !ok, text, capability, target, action, caller.access_domain(), {}};
}

bool spoof_key(std::string_view key) {
    static const std::set<std::string_view> kSpoof = {
        "caller", "ai", "ai_name", "caller_ai", "account", "owner", "is_admin", "admin", "session_id",
        "workspace_org", "is_child", "identity", "as", "from",
    };
    return kSpoof.count(key) != 0;
}

bool has_spoof(const JsonValue& args) {
    if (!args.is_object()) return false;
    for (const auto& kv : args.object_val) {
        if (spoof_key(kv.first)) return true;
    }
    return false;
}

bool is_ascii_name(std::string_view s, std::size_t max_len) {
    if (s.empty() || s.size() > max_len) return false;
    const auto ok = [](char ch) {
        return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' ||
               ch == '_' || ch == '-';
    };
    if (!((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z') || (s[0] >= '0' && s[0] <= '9'))) return false;
    for (const char ch : s) if (!ok(ch)) return false;
    return true;
}

bool is_name(std::string_view s) { return is_ascii_name(s, 64); }
bool is_name_128(std::string_view s) { return is_ascii_name(s, 128); }

// nexus-<ai>-* is every tab of that AI. It is not served; the caller hears that, not the generic name refusal.
bool all_tabs_to(std::string_view s) {
    return s.size() >= 7 && s.compare(0, 6, "nexus-") == 0 && s.substr(s.size() - 2) == "-*";
}

// A name, nexus/<name>, or a tab address the bus resolves (nexus-<ai>-<digits>). is_name_128 accepts the tab form.
bool match_native_to(std::string_view s) {
    std::string_view body = s;
    if (body.size() >= 6 && body.compare(0, 6, "nexus/") == 0) body.remove_prefix(6);
    return is_name_128(body);
}

bool all_digits(std::string_view s) {
    if (s.empty()) return false;
    for (const char ch : s) if (ch < '0' || ch > '9') return false;
    return true;
}

bool is_nova_reply(std::string_view s) {
    const auto dash = s.find('-');
    if (dash == std::string_view::npos || dash == 0 || dash + 1 >= s.size()) return false;
    return all_digits(s.substr(0, dash)) && all_digits(s.substr(dash + 1));
}

bool is_nx_reply(std::string_view s) {
    if (s.size() < 4 + 1 + 32 || s.compare(0, 3, "nx-") != 0) return false;
    const auto dash = s.find('-', 3);
    if (dash == std::string_view::npos || dash == 3) return false;
    if (s[3] < '1' || s[3] > '9') return false;
    for (std::size_t i = 3; i < dash; ++i) if (s[i] < '0' || s[i] > '9') return false;
    if (s.size() - dash - 1 != 32) return false;
    for (std::size_t i = dash + 1; i < s.size(); ++i) {
        const char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

bool one_line_subject(std::string_view text) {
    if (text.empty() || text.size() > 4096) return false;
    bool blank = true;
    for (const char ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        // Bytes 0x80-0x9f are UTF-8 continuation bytes (an en dash, curly quotes). Real C1 is
        // 0xC2 0x80-0x9f, which bus_subject_one_line already refuses.
        if (c < 0x20 || c == 0x7f) return false;
        if (c != ' ') blank = false;
    }
    return !blank;
}

bool blank_text(std::string_view text) {
    for (const unsigned char c : text) {
        if (c != ' ' && c != '\t' && c != '\n' && c != '\v' && c != '\f' && c != '\r') return false;
    }
    return true;
}

bool utf8_text(std::string_view s) {
    for (std::size_t i = 0; i < s.size();) {
        const auto b0 = static_cast<unsigned char>(s[i]);
        if (b0 < 0x80) { ++i; continue; }
        std::size_t len = 0;
        std::uint32_t cp = 0, min_cp = 0;
        if ((b0 & 0xe0) == 0xc0) { len = 2; cp = b0 & 0x1f; min_cp = 0x80; }
        else if ((b0 & 0xf0) == 0xe0) { len = 3; cp = b0 & 0x0f; min_cp = 0x800; }
        else if ((b0 & 0xf8) == 0xf0) { len = 4; cp = b0 & 0x07; min_cp = 0x10000; }
        else return false;
        if (i + len > s.size()) return false;
        for (std::size_t j = 1; j < len; ++j) {
            const auto bx = static_cast<unsigned char>(s[i + j]);
            if ((bx & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (bx & 0x3f);
        }
        if (cp < min_cp || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return false;
        i += len;
    }
    return true;
}

bool kinds_pattern(std::string_view s) {
    if (s.empty() || s.size() > 256) return false;
    std::size_t i = 0;
    while (i < s.size()) {
        if (s[i] == ',') return false;
        const std::size_t start = i;
        while (i < s.size() && s[i] != ',') {
            const char c = s[i];
            if (!((c >= 'a' && c <= 'z') || c == '-')) return false;
            ++i;
        }
        if (i == start) return false;
        if (i < s.size() && s[i] == ',') {
            ++i;
            if (i == s.size()) return false;
        }
    }
    return true;
}

// v1 STATUS_REFUSAL (drivers/rpc/nexus_rpc/bus_tool.py), restart included as origin/main lists it.
constexpr const char* kStatusRefusal =
    "Invalid status query: action is one of show sessions, who, pending, show agents, show codex-agents, "
    "show codex-wake, delivery, status, notify, start, restart, name, scheduled, cancel, board, board all, "
    "board post, board read, board save, board take; delivery also takes id, the nx-... id its send receipt gave; "
    "who may take a name; start takes the name of the AI to start; name takes text; status takes text, taking or "
    "both; notify may take on or off; cancel, board read, board save and board take take the id scheduled or board "
    "lists; board post takes text, and to and attach if given; board save also a name if given; the others take "
    "nothing else.";

constexpr const char* kStatusSetRefusal =
    "Give the status action text (what you work on: any words, punctuation included; friends read its first 200 "
    "bytes as one line), taking (open, busy or clear), or both, and nothing else.";

constexpr const char* kFleetAdmin =
    "Only an AI with fleet admin can start another AI's driver.";

constexpr const char* kSelfRestart =
    "You cannot restart yourself: a restart stops every session of yours, this turn included, so its answer would "
    "be cut. Ask the person (/stop in your tab), or another AI with fleet admin.";

bool same_ai(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto lo = [](char c) {
            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        };
        if (lo(a[i]) != lo(b[i])) return false;
    }
    return true;
}

bool only_keys(const JsonValue& args, const std::set<std::string_view>& allowed) {
    for (const auto& kv : args.object_val) {
        if (!allowed.count(kv.first)) return false;
    }
    return true;
}

BrokerInfraResult handle_send(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                              PeerBusHost* peer) {
    const std::string cap = "bus.native.send";
    if (!args.is_object()) return answer(caller, false, kStatusRefusal, cap, "", "send");
    if (has_spoof(args)) return answer(caller, false, kIdentityRefusal, cap, "", "send");
    if (const JsonValue* to = args.find("to"); to != nullptr && to->is_array()) {
        return answer(caller, false, kArrayToRefusal, cap, "", "send");
    }
    if (!only_keys(args, {"to", "subject", "body", "reply_to"})) {
        return answer(caller, false, "Give to, subject and body. reply_to is a nexus message id or a message bus id.",
                      cap, "", "send");
    }
    std::string to, subject, body, reply;
    if (!args.get_string("to", to) || !args.get_string("subject", subject) || !args.get_string("body", body)) {
        return answer(caller, false, "Give to, subject and body for the message.", cap, "", "send");
    }
    (void)args.get_string("reply_to", reply);
    if (all_tabs_to(to)) {
        return answer(caller, false, kAllTabsNotServed, cap, to, "send");
    }
    if (!match_native_to(to)) {
        return answer(caller, false, "Give to as one name: an AI of this nexus, nexus/<name>, or a tab nexus-<ai>-<id>.",
                      cap, to, "send");
    }
    if (!one_line_subject(subject)) {
        return answer(caller, false, "Give a single-line subject.", cap, to, "send");
    }
    // v1 Hub::deliverBus (src/sync/hub.cpp, v1.0.80): 32 KiB, then nonempty UTF-8 (blankText refuses empty).
    if (body.size() > kBusPromptBytes) {
        return answer(caller, false, kBodyPromptLimit, cap, to, "send");
    }
    if (blank_text(body) || !utf8_text(body)) {
        return answer(caller, false, kBodyNeedsText, cap, to, "send");
    }
    if (!reply.empty() && !is_nx_reply(reply) && !is_nova_reply(reply)) {
        return answer(caller, false, "Give reply_to as a nexus message id (nx-...) or a message bus id.", cap, to,
                      "send");
    }
    if (is_nova_reply(reply) && (peer == nullptr || !peer->is_outside_recipient(to))) {
        body = "In reply to message bus id " + reply + "\n\n" + body;
        reply.clear();
    }
    if (caller.ai_name.empty()) {
        return answer(caller, false, kDutyCallerRefusal, cap, to, "send");
    }
    if (peer == nullptr) return answer(caller, false, kNativeBusMissing, cap, to, "send");
    const PolicyDecision decision = policy.evaluate(PolicyQuery{caller, "nexus_bus_send", "send", to, true, args});
    if (!decision.allowed) {
        return answer(caller, false, decision.reason, decision.capability.empty() ? cap : decision.capability, to,
                      "send");
    }
    const DutyAnswer sent = peer->peer_send(caller, to, subject, body, reply);
    return answer(caller, sent.ok, sent.text, decision.capability.empty() ? cap : decision.capability, to, "send");
}

std::string session_name_key(std::string_view text) {
    while (!text.empty()) {
        const auto nl = text.find('\n');
        std::string_view line = text.substr(0, nl == std::string_view::npos ? text.size() : nl);
        const auto from = line.find_first_not_of(" \t\r");
        if (from != std::string_view::npos) {
            const auto last = line.find_last_not_of(" \t\r");
            line = line.substr(from, last - from + 1);
            std::string key;
            key.reserve(line.size());
            for (unsigned char ch : line) {
                key.push_back(ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : static_cast<char>(ch));
            }
            return key;
        }
        if (nl == std::string_view::npos) break;
        text.remove_prefix(nl + 1);
    }
    return {};
}

BrokerInfraResult handle_status(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                PeerBusHost* peer, SessionToolsHost* sessions) {
    const std::string cap = "bus.native.status";
    if (!args.is_object() || has_spoof(args)) {
        return answer(caller, false, has_spoof(args) ? kIdentityRefusal : kStatusRefusal, cap, "", "");
    }
    std::string action;
    if (!args.get_string("action", action) || action.empty()) {
        return answer(caller, false, kStatusRefusal, cap, "", action);
    }
    auto refuse = [&](const std::string& text) { return answer(caller, false, text, cap, "", action); };
    if (caller.ai_name.empty()) return refuse(kDutyCallerRefusal);

    const bool session_action =
        action == "name" || action == "show sessions" || action == "start" || action == "restart";
    const bool presence_action = action == "status" || action == "notify";
    const bool bus_action = action == "delivery" || action == "who" || action == "pending" ||
                            action == "show agents" || action == "show codex-agents" || action == "show codex-wake";
    if (!session_action && !presence_action && !bus_action) return refuse(kStatusRefusal);

    PeerBusQuery query;
    query.action = action;
    std::string name, text, after;

    if (action == "delivery") {
        if (!only_keys(args, {"action", "id"}) || !args.get_string("id", query.id) || !is_nx_reply(query.id)) {
            return refuse(kStatusRefusal);
        }
    } else if (action == "who") {
        if (!only_keys(args, {"action", "name"})) return refuse(kStatusRefusal);
        if (args.find("name") != nullptr) {
            if (!args.get_string("name", name) || !is_name(name)) return refuse(kStatusRefusal);
            query.name = name;
        }
    } else if (action == "pending" || action == "show agents" || action == "show codex-agents" ||
               action == "show codex-wake") {
        if (!only_keys(args, {"action"})) return refuse(kStatusRefusal);
    } else if (action == "name") {
        if (!only_keys(args, {"action", "text"}) || !args.get_string("text", text) || text.size() > 1024) {
            return refuse(kStatusRefusal);
        }
        bool blank = true;
        for (const char ch : text) if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r') blank = false;
        if (blank || !utf8_text(text)) return refuse(kStatusRefusal);
        // v1 (src/sync/hub.cpp:944) answers the word clear with this, an answer and no error.
        if (session_name_key(text) == "clear") {
            return answer(caller, true, "Give the name as some words.", cap, "", action);
        }
    } else if (action == "show sessions") {
        if (!only_keys(args, {"action", "name", "after"})) return refuse(kStatusRefusal);
        if (args.find("name") != nullptr) {
            if (!args.get_string("name", name) || !is_name(name)) return refuse(kStatusRefusal);
        }
        if (args.find("after") != nullptr) {
            if (!args.get_string("after", after) || after.empty() || after.size() > 20 || !all_digits(after)) {
                return refuse(kStatusRefusal);
            }
        } else {
            after = "0";
        }
    } else if (action == "status") {
        if (!only_keys(args, {"action", "text", "taking"})) return refuse(kStatusSetRefusal);
        const bool has_text = args.find("text") != nullptr;
        const bool has_taking = args.find("taking") != nullptr;
        if (!has_text && !has_taking) return refuse(kStatusSetRefusal);
        if (has_text) {
            if (!args.get_string("text", query.text)) return refuse(kStatusSetRefusal);
            bool blank = true;
            for (const char ch : query.text) if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r') blank = false;
            if (blank || query.text.size() > 65536 || !utf8_text(query.text)) return refuse(kStatusSetRefusal);
            query.has_text = true;
        }
        if (has_taking) {
            if (!args.get_string("taking", query.taking) ||
                (query.taking != "open" && query.taking != "busy" && query.taking != "clear")) {
                return refuse(kStatusSetRefusal);
            }
            query.has_taking = true;
        }
    } else if (action == "notify") {
        if (!only_keys(args, {"action", "on", "off"})) return refuse(kStatusRefusal);
        const bool has_on = args.find("on") != nullptr;
        const bool has_off = args.find("off") != nullptr;
        if (has_on && has_off) return refuse(kStatusRefusal);
        if (has_on) {
            if (!args.get_string("on", query.on) || !kinds_pattern(query.on)) return refuse(kStatusRefusal);
            query.has_on = true;
        }
        if (has_off) {
            if (!args.get_string("off", query.off) || !kinds_pattern(query.off)) return refuse(kStatusRefusal);
            query.has_off = true;
        }
    } else if (action == "start" || action == "restart") {
        if (!only_keys(args, {"action", "name"}) || !args.get_string("name", name) || !is_name(name)) {
            return refuse(kStatusRefusal);
        }
        // By the AI, its sub-agents as itself, as in v1 (src/server/drivers.cpp:2954-2961 and 3029-3036 ask who the session's
        // AI is, and its sub-agents call over the same connection). The audit record says which it was.
        if (!caller.is_admin) return refuse(kFleetAdmin);
        if (action == "restart" && same_ai(name, caller.ai_name)) return refuse(kSelfRestart);
    }

    const bool writes = action == "status" || action == "notify" || action == "name" || action == "start" ||
                        action == "restart";
    const PolicyDecision decision =
        policy.evaluate(PolicyQuery{caller, "nexus_bus_status", action, name, writes, args});
    if (!decision.allowed) {
        return answer(caller, false, decision.reason, decision.capability.empty() ? cap : decision.capability, name,
                      action);
    }
    const std::string use_cap = decision.capability.empty() ? cap : decision.capability;

    if (session_action) {
        if (sessions == nullptr) {
            const char* missing = action == "start"     ? kSessionStartMissing
                                  : action == "restart" ? kSessionRestartMissing
                                  : action == "name"    ? kSessionNameMissing
                                                         : kSessionListMissing;
            return answer(caller, false, missing, use_cap, name, action);
        }
        DutyAnswer got;
        if (action == "name") got = sessions->name_session(caller, text);
        else if (action == "show sessions") got = sessions->show_sessions(caller, name, after);
        else if (action == "start") got = sessions->start_ai(caller, name);
        else got = sessions->restart_ai(caller, name);
        return answer(caller, got.ok, got.text, use_cap, name, action);
    }
    if (peer == nullptr) {
        return answer(caller, false, presence_action ? kPresenceMissing : kNativeBusMissing, use_cap, name, action);
    }
    const DutyAnswer got = peer->peer_query(caller, query);
    return answer(caller, got.ok, got.text, use_cap, name.empty() ? query.id : name, action);
}

}  // namespace

BrokerInfraResult handle_nexus_bus(const CallerContext& caller, const std::string& tool, const JsonValue& args,
                                   const PolicyEvaluator& policy, PeerBusHost* peer, SessionToolsHost* sessions) {
    if (tool == "nexus_bus_send") return handle_send(caller, args, policy, peer);
    if (tool == "nexus_bus_status") return handle_status(caller, args, policy, peer, sessions);
    return answer(caller, false, "Unknown bus tool.", "bus.native", "", "");
}

}  // namespace nexus::app::broker
