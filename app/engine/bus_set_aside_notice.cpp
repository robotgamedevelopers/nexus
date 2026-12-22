#include "app/engine/bus_set_aside_notice.h"

#include <charconv>
#include <cstdint>
#include <map>
#include <system_error>

namespace nexus::app::engine {

namespace {

std::string counts_json(const std::map<std::string, std::size_t>& counts) {
    std::string out = "{";
    for (const auto& [kind, n] : counts) {
        if (out.size() > 1) out += ",";
        out += "\"" + kind + "\":" + std::to_string(n);
    }
    return out + "}";
}

bool is_record_kind(const std::string& kind) { return kind == "msg" || kind == "wake" || kind == "board"; }

std::uint64_t bus_session_number(const std::string& sid) {
    std::uint64_t v = 0;
    const char* first = sid.data();
    const char* last = sid.data() + sid.size();
    const auto [ptr, ec] = std::from_chars(first, last, v);
    return (ec == std::errc{} && ptr == last) ? v : 0;
}

}  // namespace

std::string set_aside_notice_args(const std::vector<bus::SetAsideMove>& moves) {
    std::map<std::string, std::size_t> corrupt, newer;
    for (const auto& mv : moves) {
        // The kind comes from the bus's own decoder ("msg", "wake", "board"); anything else is not named.
        if (!is_record_kind(mv.kind)) continue;
        ++(mv.newer ? newer : corrupt)[mv.kind];
    }
    return "[{\"corrupt\":" + counts_json(corrupt) + ",\"newer\":" + counts_json(newer) + "}]";
}

std::vector<std::string> set_aside_notice_sessions(const drivers::DriverSessionManager& drivers,
                                                   const bus::BusState& bus_state,
                                                   const std::function<bool(const std::string&)>& is_admin) {
    const auto archived = [&](const std::string& sid) {
        const std::uint64_t n = bus_session_number(sid);
        for (const auto& s : bus_state.sessions) {
            if (s.id == n) return s.archived;
        }
        return false;
    };
    std::vector<std::string> admin, everyone;
    for (const auto& sid : drivers.session_ids()) {
        const drivers::SessionSnapshot* snap = drivers.session(sid);
        if (snap == nullptr || archived(sid)) continue;
        everyone.push_back(sid);
        if (is_admin && is_admin(snap->config.ai_name)) admin.push_back(sid);
    }
    return admin.empty() ? everyone : admin;
}

}  // namespace nexus::app::engine
