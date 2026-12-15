// nexus application, layer A7: nexus_duty (docs/coming-back.md), the call's checks; the presence itself is the host's.
#include "app/broker/duty_tool.h"

#include <set>
#include <string_view>
#include <utility>

namespace nexus::app::broker {
namespace {

BrokerInfraResult duty_result(bool ok, std::string action, const CallerContext& caller, std::string text) {
    BrokerInfraResult r;
    r.ok = ok;
    r.refused = !ok;
    r.text = std::move(text);
    r.capability = action.empty() ? "duty" : "duty." + action;
    r.target = caller.ai_name;
    r.action = std::move(action);
    r.domain = caller.access_domain();
    return r;
}

bool digits(std::string_view s) {
    if (s.empty()) return false;
    for (const char c : s) if (c < '0' || c > '9') return false;
    return true;
}

// v1's schema pattern: ^(?:\+[1-9][0-9]{0,5}[mh]|[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z)$.
// Whether it is in the future and within a week is the host's check (v1 untilOf, v2 bus until_of).
bool until_shaped(std::string_view u) {
    if (u.size() >= 3 && u.size() <= 8 && u.front() == '+' && (u.back() == 'm' || u.back() == 'h')) {
        const std::string_view n = u.substr(1, u.size() - 2);
        return digits(n) && n.front() != '0';
    }
    if (u.size() != 20 || u[4] != '-' || u[7] != '-' || u[10] != 'T' || u[13] != ':' || u[16] != ':' || u[19] != 'Z') {
        return false;
    }
    return digits(u.substr(0, 4)) && digits(u.substr(5, 2)) && digits(u.substr(8, 2)) && digits(u.substr(11, 2)) &&
           digits(u.substr(14, 2)) && digits(u.substr(17, 2));
}

// One line of valid UTF-8 with no control characters (v1 oneLine).
bool one_line(std::string_view s, std::size_t max_bytes) {
    if (s.empty() || s.size() > max_bytes) return false;
    std::size_t i = 0;
    while (i < s.size()) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 0x20 || c == 0x7f) return false;
        std::size_t len = 1;
        if (c >= 0x80) {
            if (c >= 0xc2 && c <= 0xdf) len = 2;
            else if (c >= 0xe0 && c <= 0xef) len = 3;
            else if (c >= 0xf0 && c <= 0xf4) len = 4;
            else return false;
            if (i + len > s.size()) return false;
            for (std::size_t k = 1; k < len; ++k) {
                if ((static_cast<unsigned char>(s[i + k]) & 0xc0) != 0x80) return false;
            }
            const auto c1 = static_cast<unsigned char>(s[i + 1]);
            if ((c == 0xe0 && c1 < 0xa0) || (c == 0xed && c1 > 0x9f) || (c == 0xf0 && c1 < 0x90) ||
                (c == 0xf4 && c1 > 0x8f)) {
                return false;
            }
            if (len == 2 && c == 0xc2 && c1 >= 0x80 && c1 <= 0x9f) return false;  // C1 controls
        }
        i += len;
    }
    return true;
}

}  // namespace

BrokerInfraResult handle_duty(const CallerContext& caller, const JsonValue& args, DutyHost* host) {
    if (!args.is_object()) return duty_result(false, "", caller, "nexus_duty: arguments must be a JSON object.");
    static const std::set<std::string_view> allowed = {"state", "until", "note"};
    for (const auto& kv : args.object_val) {
        if (!allowed.count(kv.first)) {
            return duty_result(false, "", caller,
                               "nexus_duty: unknown argument '" + kv.first + "'; it takes state, until and note.");
        }
        if (!kv.second.is_string()) {
            return duty_result(false, "", caller, "nexus_duty: " + kv.first + " must be a string.");
        }
    }
    // Presence is the AI's own: set from its own conversation, never by a child working for it (v1: "Ask from a
    // configured nexus AI's conversation").
    if (caller.is_child) {
        return duty_result(false, "", caller,
                           "Your presence is set from your own conversation, not by a child agent: ask from a "
                           "configured nexus AI's conversation.");
    }
    DutyAsk ask;
    ask.ai = caller.ai_name;
    ask.session_id = caller.session_id;
    (void)args.get_string("state", ask.state);
    (void)args.get_string("until", ask.until);
    (void)args.get_string("note", ask.note);
    const std::string action = ask.state.empty() ? "show" : ask.state;
    if (!ask.state.empty()) {
        if (ask.state != "on" && ask.state != "available" && ask.state != "off") {
            return duty_result(false, "", caller, "Give state as on, available or off (or none, to ask what it is).");
        }
        if (!ask.until.empty() && !until_shaped(ask.until)) {
            return duty_result(false, action, caller,
                               "Give until as +<n>m or +<n>h from now, or a UTC time after now such as "
                               "2026-12-01T18:00:00Z.");
        }
        if (args.find("note") != nullptr && !one_line(ask.note, kMaxDutyNoteBytes)) {
            return duty_result(false, action, caller,
                               "Give the note as one line of at most " + std::to_string(kMaxDutyNoteBytes) + " bytes.");
        }
    } else {
        ask.until.clear();
        ask.note.clear();
    }
    if (host == nullptr) {
        return duty_result(false, action, caller, "nexus_duty: this server keeps no presence (no bus is wired).");
    }
    const DutyAnswer answer = host->duty(ask);
    return duty_result(answer.ok, action, caller, answer.text);
}

}  // namespace nexus::app::broker
