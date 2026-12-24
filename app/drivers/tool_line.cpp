#include "tool_line.h"

namespace nexus::app::drivers {
namespace {

constexpr std::size_t kSummaryUnits = 200;
constexpr std::size_t kMaxEntryBytes = 32u * 1024u;
constexpr std::string_view kEllipsis = "\xE2\x80\xA6";

bool json_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

std::size_t skip_space(std::string_view s, std::size_t at) {
    while (at < s.size() && json_space(s[at])) ++at;
    return at;
}

// Past the string whose opening quote is at `at`.
std::size_t skip_string(std::string_view s, std::size_t at) {
    for (++at; at < s.size(); ++at) {
        if (s[at] == '\\') ++at;
        else if (s[at] == '"') return at + 1;
    }
    return s.size();
}

// Past the value at `at`.
std::size_t skip_value(std::string_view s, std::size_t at) {
    std::size_t depth = 0;
    while (at < s.size()) {
        const char c = s[at];
        if (c == '"') {
            at = skip_string(s, at);
            if (depth == 0) return at;
            continue;
        }
        if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            if (depth == 0) return at;
            if (--depth == 0) return at + 1;
        } else if (depth == 0 && (c == ',' || json_space(c))) {
            return at;
        }
        ++at;
    }
    return at;
}

// JSON text without the white space between its tokens, as JSON.stringify writes it.
std::string compact(std::string_view s) {
    std::string out;
    for (std::size_t at = 0; at < s.size();) {
        if (s[at] == '"') {
            const std::size_t end = skip_string(s, at);
            out.append(s.substr(at, end - at));
            at = end;
        } else {
            if (!json_space(s[at])) out.push_back(s[at]);
            ++at;
        }
    }
    return out;
}

std::size_t character_bytes(std::string_view s, std::size_t at) {
    std::size_t n = 1;
    while (at + n < s.size() && (static_cast<unsigned char>(s[at + n]) & 0xC0) == 0x80) ++n;
    return n;
}

// The line breakers of v1's oneLine, as UTF-8.
bool line_breaker(std::string_view ch) {
    const auto b = [&](std::size_t i) { return static_cast<unsigned char>(ch[i]); };
    if (ch.size() == 1) return b(0) < 0x20 || b(0) == 0x7F;
    if (ch.size() == 2) return b(0) == 0xC2 && b(1) >= 0x80 && b(1) <= 0x9F;
    return ch.size() == 3 && b(0) == 0xE2 && b(1) == 0x80 && (b(2) == 0xA8 || b(2) == 0xA9);
}

// What JavaScript's trim takes besides the line breakers.
bool trimmed(std::string_view ch) {
    return ch == " " || ch == "\xC2\xA0" || ch == "\xEF\xBB\xBF" || ch == "\xE1\x9A\x80" || ch == "\xE2\x80\xAF" ||
           ch == "\xE2\x81\x9F" || ch == "\xE3\x80\x80" ||
           (ch.size() == 3 && ch[0] == '\xE2' && ch[1] == '\x80' && static_cast<unsigned char>(ch[2]) >= 0x80 &&
            static_cast<unsigned char>(ch[2]) <= 0x8A);
}

}  // namespace

std::string one_line(std::string_view s) {
    std::string out;
    std::size_t end = 0;    // past the last character trim keeps
    bool broken = false;
    for (std::size_t at = 0; at < s.size();) {
        const std::size_t n = character_bytes(s, at);
        const std::string_view ch = s.substr(at, n);
        at += n;
        if (line_breaker(ch)) {
            if (!broken && !out.empty()) out.push_back(' ');
            broken = true;
            continue;
        }
        broken = false;
        if (trimmed(ch)) {
            if (!out.empty()) out.append(ch);
            continue;
        }
        out.append(ch);
        end = out.size();
    }
    out.resize(end);
    return out;
}

std::string cut_units(std::string_view s, std::size_t max) {
    std::size_t units = 0;
    std::size_t end = 0;    // past the last whole character within max - 1 units
    for (std::size_t at = 0; at < s.size();) {
        const std::size_t n = character_bytes(s, at);
        units += n >= 4 ? 2 : 1;
        at += n;
        if (units + 1 <= max) end = at;
    }
    if (units <= max) return std::string(s);
    return std::string(s.substr(0, end)) + std::string(kEllipsis);
}

std::string claude_tool_summary(std::string_view name, const JsonValue* input, std::string_view raw_input) {
    const auto field = [&](const char* key) -> std::string {
        return input != nullptr ? input->get_str(key).value_or("") : std::string();
    };
    if (name == "nexus_ask_secret" || name == "mcp__nexus__nexus_ask_secret") {
        const std::string account = field("account"), what = field("what"), why = field("why");
        if (!account.empty() && !what.empty())
            return cut_units(one_line(account + " " + what + (why.empty() ? "" : ": " + why)), kSummaryUnits);
    }
    for (const char* key : {"command", "file_path", "notebook_path", "path", "pattern", "url", "query", "description",
                            "prompt"}) {
        const std::string value = field(key);
        if (!value.empty()) return cut_units(one_line(value), kSummaryUnits);
    }
    const std::string json = compact(raw_input);
    return cut_units(one_line(json.empty() || json == "{}" ? name : std::string_view(json)), kSummaryUnits);
}

std::string_view raw_member(std::string_view s, std::string_view key) {
    std::size_t at = skip_space(s, 0);
    if (at >= s.size() || s[at] != '{') return {};
    at = skip_space(s, at + 1);
    while (at < s.size() && s[at] == '"') {
        const std::size_t name_end = skip_string(s, at);
        const std::string_view name = s.substr(at + 1, name_end - at - 2);
        at = skip_space(s, name_end);
        if (at >= s.size() || s[at] != ':') return {};
        at = skip_space(s, at + 1);
        const std::size_t end = skip_value(s, at);
        if (name == key) return s.substr(at, end - at);
        at = skip_space(s, end);
        if (at >= s.size() || s[at] != ',') return {};
        at = skip_space(s, at + 1);
    }
    return {};
}

std::string_view raw_element(std::string_view s, std::size_t index) {
    std::size_t at = skip_space(s, 0);
    if (at >= s.size() || s[at] != '[') return {};
    at = skip_space(s, at + 1);
    while (at < s.size() && s[at] != ']') {
        const std::size_t end = skip_value(s, at);
        if (index-- == 0) return s.substr(at, end - at);
        at = skip_space(s, end);
        if (at >= s.size() || s[at] != ',') return {};
        at = skip_space(s, at + 1);
    }
    return {};
}

std::string tool_entry_line(std::string_view name, std::string_view summary) {
    std::string line = std::string(name) + ": " + std::string(summary);
    if (line.size() > kMaxEntryBytes) {
        std::size_t cut = kMaxEntryBytes;
        while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xC0) == 0x80) --cut;
        line.resize(cut);
    }
    return line;
}

}  // namespace nexus::app::drivers
