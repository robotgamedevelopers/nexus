// nexus application, layer A7: session naming and show sessions for nexus_bus_status (see session_directory.h).
#include "app/broker/session_directory.h"

#include <algorithm>
#include <charconv>
#include <set>
#include <system_error>

namespace nexus::app::broker {

namespace {

constexpr std::string_view kNameRefusal =
    "Give the name action the session's name as text (some words), and nothing else.";
constexpr std::string_view kListRefusal = "List tabs with an optional AI name and last session ID.";

constexpr std::string_view kAfterRefusal = "Only show sessions takes after.";

// A refusal by the tool's own argument check: v1's driver answered these with isError true (bus-sender.ts).
BrokerInfraResult refused(std::string action, std::string cap, AccessDomain dom, std::string why) {
    return BrokerInfraResult{false, true, std::move(why), std::move(cap), {}, std::move(action), dom, {}};
}

// The server's own answer, a refusal in words included ("No such Nexus AI."): v1 gave these as the bus result, isError
// false (src/server/drivers.cpp bus-result; bus-sender.ts isError: Boolean(error)).
BrokerInfraResult answered(std::string action, std::string cap, AccessDomain dom, std::string text) {
    return BrokerInfraResult{true, false, std::move(text), std::move(cap), {}, std::move(action), dom, {}};
}

// Text length in UTF-16 units, as v1's driver measured it (text.length): a code point above U+FFFF counts two.
std::size_t utf16_units(std::string_view s) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        if ((c & 0xC0) == 0x80) continue;
        n += (c >= 0xF0) ? 2 : 1;
    }
    return n;
}

bool all_digits(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// One UTF-8 sequence at `i`: its code point and length, or false for a malformed one.
bool next_code_point(std::string_view s, std::size_t& i, std::uint32_t& cp) {
    const auto b = [&](std::size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char c = b(i);
    std::size_t n = 0;
    if (c < 0x80) { cp = c; n = 1; }
    else if ((c & 0xE0) == 0xC0) { cp = c & 0x1Fu; n = 2; }
    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0Fu; n = 3; }
    else if ((c & 0xF8) == 0xF0) { cp = c & 0x07u; n = 4; }
    else return false;
    if (i + n > s.size()) return false;
    for (std::size_t k = 1; k < n; ++k) {
        if ((b(i + k) & 0xC0) != 0x80) return false;
        cp = (cp << 6) | (b(i + k) & 0x3Fu);
    }
    if ((n == 2 && cp < 0x80) || (n == 3 && cp < 0x800) || (n == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
        (cp >= 0xD800 && cp <= 0xDFFF))
        return false;
    i += n;
    return true;
}

// A control or bidirectional-override character: never kept in a name another AI or the session menu shows.
bool is_control_or_bidi(std::uint32_t cp) {
    return cp < 0x20 || (cp >= 0x7F && cp <= 0x9F) || cp == 0x061C || cp == 0x200E || cp == 0x200F ||
           (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069) || cp == 0xFEFF;
}

bool valid_ai_filter(std::string_view name) {
    if (name.empty() || name.size() > 128) return false;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!alnum && (i == 0 || (c != '.' && c != '_' && c != '-'))) return false;
    }
    return true;
}

// One cell of a tab-separated line: no tab, newline or carriage return (v1 Hub::busStatus).
std::string cell(std::string text, std::string_view empty_as) {
    if (text.empty()) return std::string(empty_as);
    for (char& c : text)
        if (c == '\n' || c == '\t' || c == '\r') c = ' ';
    return text;
}

}  // namespace

std::string session_name_from_text(std::string_view text) {
    std::string out;
    while (!text.empty()) {
        const auto end = text.find('\n');
        std::string_view line = text.substr(0, end);
        const auto from = line.find_first_not_of(" \t\r");
        if (from != std::string_view::npos) {
            line = line.substr(from, line.find_last_not_of(" \t\r") - from + 1);
            std::size_t at = 0, chars = 0;
            while (at < line.size() && chars < kSessionNameChars) {
                ++at;
                while (at < line.size() && (static_cast<unsigned char>(line[at]) & 0xC0) == 0x80) ++at;
                ++chars;
            }
            out = at < line.size() ? std::string(line.substr(0, at)) + "…" : std::string(line);
            break;
        }
        if (end == std::string_view::npos) break;
        text.remove_prefix(end + 1);
    }
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string format_show_sessions(std::vector<SessionListing> rows, std::string_view ai, std::uint64_t after) {
    rows.erase(std::remove_if(rows.begin(), rows.end(),
                              [&](const SessionListing& r) { return r.id <= after || (ai != "*" && r.ai != ai); }),
               rows.end());
    std::sort(rows.begin(), rows.end(), [](const SessionListing& a, const SessionListing& b) { return a.id < b.id; });
    rows.erase(std::unique(rows.begin(), rows.end(),
                           [](const SessionListing& a, const SessionListing& b) { return a.id == b.id; }),
               rows.end());
    // Each tab's model and effort as it runs now: after the address, so a reader of the first four columns reads
    // them as before (v1 #1213).
    std::string out = "ID\tAI\tTab name\tAddress\tModel\tEffort";
    std::size_t count = 0;
    for (const auto& r : rows) {
        if (++count > kSessionsPage) return out + "\nMore sessions: repeat with after=" + std::to_string(after);
        const std::string id = std::to_string(r.id);
        out += "\n" + id + "\t" + r.ai + "\t" + cell(r.name, "new session") + "\tnexus-" + r.ai + "-" + id + "\t" +
               cell(r.model, "default") + "\t" + cell(r.effort, "default");
        after = r.id;
    }
    return out;
}

bool is_session_directory_call(std::string_view tool_name, const JsonValue& args) {
    if (tool_name != "nexus_bus_status" || !args.is_object()) return false;
    std::string action;
    (void)args.get_string("action", action);
    // after on any action is the directory's to answer: only show sessions takes it (v1 bus-sender.ts).
    return action == "name" || action == "show sessions" || args.find("after") != nullptr;
}

BrokerInfraResult handle_session_directory(const CallerContext& caller, const JsonValue& args,
                                           const PolicyEvaluator& policy, SessionDirectoryHost* host) {
    std::string action;
    (void)args.get_string("action", action);
    const bool naming = action == "name";
    const std::string cap = naming ? "bus.name" : "bus.show-sessions";
    const AccessDomain dom = caller.access_domain();
    if (action != "show sessions" && args.find("after") != nullptr)
        return refused(action, "bus.status", dom, std::string(kAfterRefusal));

    // The arguments each action takes, and nothing else (v1 bus_tool.py status_line, bus-sender.ts statusLine).
    const std::set<std::string_view> allowed =
        naming ? std::set<std::string_view>{"action", "text"} : std::set<std::string_view>{"action", "name", "after"};
    for (const auto& kv : args.object_val)
        if (!allowed.count(kv.first)) return refused(action, cap, dom, std::string(naming ? kNameRefusal : kListRefusal));

    std::string text, ai = "*";
    std::uint64_t after = 0;
    bool bad_after = false;
    if (naming) {
        const JsonValue* tv = args.find("text");
        if (tv == nullptr || !tv->is_string() || utf16_units(tv->string_val) > 1024 ||
            tv->string_val.find_first_not_of(" \t\r\n") == std::string::npos)
            return refused(action, cap, dom, std::string(kNameRefusal));
        text = tv->string_val;
    } else {
        if (const JsonValue* nv = args.find("name")) {
            if (!nv->is_string() || !valid_ai_filter(nv->string_val)) return refused(action, cap, dom, std::string(kListRefusal));
            ai = nv->string_val;
        }
        if (const JsonValue* av = args.find("after")) {
            // ^[0-9]{1,20}$ as v1's driver checked it; a 20-digit ID past 2^64-1 is the server's "Invalid session ID."
            if (!av->is_string() || av->string_val.size() > 20 || !all_digits(av->string_val))
                return refused(action, cap, dom, std::string(kListRefusal));
            const std::string& s = av->string_val;
            const auto parsed = std::from_chars(s.data(), s.data() + s.size(), after);
            if (parsed.ec != std::errc{} || parsed.ptr != s.data() + s.size()) bad_after = true;
        }
    }

    PolicyQuery pq{caller, "nexus_bus_status", action, naming ? caller.session_id : ai, naming, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) return refused(action, dec.capability.empty() ? cap : dec.capability, dec.domain, dec.reason);
    if (host == nullptr) return refused(action, dec.capability, dec.domain, "refused: session directory unavailable");

    if (naming) {
        const std::string name = session_name_from_text(text);
        if (name.empty() || name == "clear") return answered(action, dec.capability, dec.domain, "Give the name as some words.");
        // A guard v1 did not have: the name reaches the session menu and every reader of show sessions, so a control
        // or direction-override character is refused rather than kept. A tab inside the line is kept, as v1 kept it
        // (show sessions shows it as a space).
        std::string kept;
        for (std::size_t i = 0; i < name.size();) {
            std::uint32_t cp = 0;
            const std::size_t from = i;
            if (!next_code_point(name, i, cp))
                return refused(action, dec.capability, dec.domain, "The name must be UTF-8 text.");
            if (cp != '\t' && is_control_or_bidi(cp))
                return refused(action, dec.capability, dec.domain,
                               "The name cannot hold control or text-direction characters.");
            kept.append(name, from, i - from);
        }
        std::string why;
        if (!host->name_session(caller.ai_name, caller.session_id, kept, why))
            return answered(action, dec.capability, dec.domain, "The name was not kept: " + why);
        return BrokerInfraResult{true, false,
                                 "This session is named \"" + kept + "\": its AI's session menu shows it.",
                                 dec.capability, caller.session_id, action, dec.domain, {}};
    }

    if (bad_after) return answered(action, dec.capability, dec.domain, "Invalid session ID.");
    if (ai != "*" && !host->is_nexus_ai(ai)) return answered(action, dec.capability, dec.domain, "No such Nexus AI.");
    std::vector<SessionListing> rows = host->open_sessions();
    // Only nexus AIs' sessions are listed (v1: accounts_->aiNamed(owner)).
    rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const SessionListing& r) { return !host->is_nexus_ai(r.ai); }),
               rows.end());
    return BrokerInfraResult{true, false, format_show_sessions(std::move(rows), ai, after), dec.capability, ai, action,
                             dec.domain, {}};
}

}  // namespace nexus::app::broker
