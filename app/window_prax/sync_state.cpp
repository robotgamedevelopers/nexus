#include "sync_state.h"

#include "json_lite.h"

#include <charconv>
#include <cstdint>
#include <limits>
#include <system_error>

namespace nexus::app::window_prax {

namespace {

constexpr std::string_view kPrimaryPrefix = "primary:";

bool parse_session(const store::Bytes& value, std::uint64_t& out) {
    const auto* begin = reinterpret_cast<const char*>(value.data());
    const auto* end = begin + value.size();
    const auto parsed = std::from_chars(begin, end, out);
    return parsed.ec == std::errc{} && parsed.ptr == end && out != 0 &&
           out != std::numeric_limits<std::uint64_t>::max();
}

}  // namespace

std::string tab_state_json(const std::vector<store::Record>& roster, std::string_view selected_ai) {
    namespace jl = nexus::starlark::detail;
    std::string out = "{\"ais\":[";
    bool first = true;
    for (const auto& record : roster) {
        const std::string_view key = record.key;
        if (key.size() <= kPrimaryPrefix.size() || key.substr(0, kPrimaryPrefix.size()) != kPrimaryPrefix) continue;
        std::uint64_t session = 0;
        if (!parse_session(record.value, session)) continue;
        if (!first) out.push_back(',');
        first = false;
        out += "{\"name\":";
        out += jl::json_escape(key.substr(kPrimaryPrefix.size()));
        out += ",\"session\":";
        out += std::to_string(session);
        out.push_back('}');
    }
    out += "],\"selected\":";
    out += jl::json_escape(selected_ai);
    out.push_back('}');
    return out;
}

}  // namespace nexus::app::window_prax
