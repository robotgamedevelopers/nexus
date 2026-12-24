#include "muse_resume_read.h"

#include "json.h"

#include <initializer_list>
#include <map>
#include <set>

namespace nexus::app::drivers {

namespace {

std::string_view trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

// A session.resumed record's prior_turn_count: in its payload, or the record or event the payload carries.
std::optional<std::int64_t> prior_turns(const JsonValue& payload) {
    for (const JsonValue* where : {&payload, payload.get("record"), payload.get("event")}) {
        if (where == nullptr || !where->is_object()) continue;
        const JsonValue* n = where->get("prior_turn_count");
        if (n != nullptr && n->is_int()) return n->as_i64();
    }
    return std::nullopt;
}

} // namespace

MuseResumeRead read_muse_session_log(std::string_view content) {
    std::vector<std::optional<std::int64_t>> resumed;  // each session.resumed record's prior_turn_count, in order
    std::vector<std::string> order;                     // each child once, at its first control record
    std::set<std::string> seen;
    std::map<std::string, bool> admitted;  // child: its last control record is attempt_admitted, or that then closed
    std::size_t pos = 0;
    while (pos < content.size()) {
        const std::size_t nl = content.find('\n', pos);
        const std::string_view line =
            trimmed(content.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos));
        pos = nl == std::string_view::npos ? content.size() : nl + 1;
        if (line.empty()) continue;
        JsonValue obj;
        if (!parse_json(line, obj).is_ok()) return {};
        if (!obj.is_object()) continue;
        const std::string pt = obj.get_str("payload_type").value_or("");
        const JsonValue* payload = obj.get("payload");
        if (pt == "session.resumed" && payload != nullptr && payload->is_object()) {
            resumed.push_back(prior_turns(*payload));
        }
        const JsonValue* rec = (payload != nullptr && payload->is_object()) ? payload->get("record") : nullptr;
        if (rec == nullptr || !rec->is_object()) continue;
        const std::string child = rec->get_str("subagent_id").value_or("");
        if (child.empty()) continue;
        if (seen.insert(child).second) order.push_back(child);
        if (pt.rfind("subagent.control.", 0) == 0) {
            // An admission stays dangling until another control record of the child follows it; only a closed one
            // (the settle's own, or Muse's, which reads the same) leaves it dangling.
            const bool closing = pt == "subagent.control.status_updated" && rec->get_str("control_status") == "closed";
            const bool was = admitted.count(child) != 0 && admitted[child];
            admitted[child] = pt == "subagent.control.attempt_admitted" || (closing && was);
        }
    }
    MuseResumeRead out;
    const std::size_t n = resumed.size();
    if (n >= 2 && resumed[n - 2] && resumed[n - 1] && *resumed[n - 1] < *resumed[n - 2]) {
        out.rewound = std::make_pair(*resumed[n - 2], *resumed[n - 1]);
    }
    for (const auto& child : order) {
        const auto it = admitted.find(child);
        if (it != admitted.end() && it->second) out.dangling.push_back(child);
    }
    return out;
}

std::vector<std::string> muse_resume_log_lines(std::string_view session_id, const MuseResumeRead& read) {
    std::vector<std::string> out;
    const std::string head = "muse: session " + std::string(session_id) + ": ";
    if (read.rewound) {
        out.push_back(head + "its turn count went down (prior_turn_count " + std::to_string(read.rewound->first) +
                      ", then " + std::to_string(read.rewound->second) + ")");
    }
    if (!read.dangling.empty()) {
        const std::size_t n = read.dangling.size();
        out.push_back(head + std::to_string(n) + " sub-agent admission" + (n == 1 ? "" : "s") +
                      " in its log never started");
    }
    return out;
}

} // namespace nexus::app::drivers
