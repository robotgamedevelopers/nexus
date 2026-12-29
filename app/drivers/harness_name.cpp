#include "harness_name.h"

namespace nexus::app::drivers {
namespace {

bool ascii_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

}  // namespace

std::string collapse_harness_name(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    bool gap = false;
    for (std::size_t i = 0; i < raw.size();) {
        const auto c = static_cast<unsigned char>(raw[i]);
        if (ascii_space(c)) {
            gap = true;
            ++i;
            continue;
        }
        if (c < 0x20 || c == 0x7f) {
            ++i;
            continue;
        }
        if (c == 0xE2 && i + 2 < raw.size() && static_cast<unsigned char>(raw[i + 1]) == 0x80 &&
            (static_cast<unsigned char>(raw[i + 2]) == 0xA8 || static_cast<unsigned char>(raw[i + 2]) == 0xA9)) {
            gap = true;
            i += 3;
            continue;
        }
        if (gap && !out.empty()) out.push_back(' ');
        gap = false;
        std::size_t n = 1;
        if ((c & 0xE0) == 0xC0) n = 2;
        else if ((c & 0xF0) == 0xE0) n = 3;
        else if ((c & 0xF8) == 0xF0) n = 4;
        if (i + n > raw.size()) n = 1;
        out.append(raw.data() + i, n);
        i += n;
    }
    return out;
}

std::optional<std::string> codex_thread_name(const JsonValue& thread) {
    const JsonValue* name = thread.get("name");
    if (!name || !name->is_string()) return std::nullopt;
    auto collapsed = collapse_harness_name(*name->as_string());
    if (collapsed.empty()) return std::nullopt;
    return collapsed;
}

std::optional<std::string> codex_name_of(std::string_view method, const JsonValue* params,
                                        std::string_view session_id) {
    if (method != "thread/name/updated" || session_id.empty() || !params || !params->is_object()) return std::nullopt;
    if (params->get_str("threadId").value_or("") != session_id) return std::nullopt;
    const JsonValue* name = params->get("threadName");
    if (!name || !name->is_string()) return std::string();
    return collapse_harness_name(*name->as_string());
}

std::optional<std::string> muse_name_of(std::string_view method, const JsonValue* params,
                                       std::string_view session_id) {
    if (method != "session/nameChanged" || session_id.empty() || !params || !params->is_object()) return std::nullopt;
    if (params->get_str("sessionId").value_or("") != session_id) return std::nullopt;
    const JsonValue* name = params->get("name");
    if (!name || !name->is_string()) return std::string();
    return collapse_harness_name(*name->as_string());
}

std::optional<std::string> acp_title_of(std::string_view method, const JsonValue* params,
                                       std::string_view session_id) {
    if (method != "session/update" || session_id.empty() || !params || !params->is_object()) return std::nullopt;
    if (params->get_str("sessionId").value_or("") != session_id) return std::nullopt;
    const JsonValue* update = params->get("update");
    if (!update || !update->is_object()) return std::nullopt;
    if (update->get_str("sessionUpdate").value_or("") != "session_info_update") return std::nullopt;
    const JsonValue* title = update->get("title");
    if (!title) return std::nullopt;
    if (!title->is_string()) return std::string();
    return collapse_harness_name(*title->as_string());
}

}  // namespace nexus::app::drivers
