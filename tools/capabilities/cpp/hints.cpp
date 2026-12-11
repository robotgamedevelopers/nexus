#include "capabilities.h"
#include "json_mini.h"

#include <vector>

namespace nexus::capabilities {

namespace {

bool is_ascii_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

bool starts_with(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

bool is_prefix_delim(char c) {
    return c == ' ' || c == '(' || c == ';' || c == ',';
}

std::string json_quote_array(const std::vector<std::string_view>& items, std::size_t start_idx) {
    std::string out = "[";
    for (std::size_t i = start_idx; i < items.size(); ++i) {
        if (i > start_idx) {
            out.push_back(',');
        }
        out += detail::json_quote(items[i]);
    }
    out.push_back(']');
    return out;
}

std::string format_with_args(std::string_view tool, const std::vector<std::string_view>& kept) {
    std::string s = "{\"action\":";
    s += detail::json_quote(kept[0]);
    if (kept.size() > 1) {
        s += ",\"args\":";
        s += json_quote_array(kept, 1);
    }
    s.push_back('}');
    return std::string(tool) + " " + s;
}

std::string rewrite_line(std::string_view line) {
    if (line.find("nova-") == std::string_view::npos) {
        return std::string(line);
    }
    for (std::size_t pos = 0; pos < line.size(); ++pos) {
        if (pos > 0 && !is_prefix_delim(line[pos - 1])) {
            continue;
        }
        std::string_view tail = line.substr(pos);
        std::size_t label_len = 0;
        if (starts_with(tail, "next: nova-")) {
            label_len = 6;  // "next: "
        } else if (starts_with(tail, "run: nova-")) {
            label_len = 5;  // "run: "
        } else {
            continue;
        }
        std::string_view after_nova = tail.substr(label_len + 5);  // after "nova-"
        std::string_view family;
        if (starts_with(after_nova, "sprint ")) {
            family = "sprint";
        } else if (starts_with(after_nova, "sandbox ")) {
            family = "sandbox";
        } else if (starts_with(after_nova, "fleet ")) {
            family = "fleet";
        } else if (starts_with(after_nova, "config ")) {
            family = "config";
        } else {
            continue;
        }
        std::string_view rest = after_nova.substr(family.size() + 1);
        std::string call;
        if (!hint_call(family, rest, call)) {
            return std::string(line);
        }
        std::string out(line.substr(0, pos + label_len));
        out += call;
        return out;
    }
    return std::string(line);
}

}  // namespace

bool hint_call(std::string_view family, std::string_view rest, std::string& out) {
    if (rest.find_first_of("|;&$`'\"\\") != std::string_view::npos) {
        return false;
    }
    std::vector<std::string_view> words;
    std::size_t i = 0;
    while (i < rest.size()) {
        while (i < rest.size() && is_ascii_ws(rest[i])) {
            ++i;
        }
        std::size_t start = i;
        while (i < rest.size() && !is_ascii_ws(rest[i])) {
            ++i;
        }
        if (i > start) {
            words.push_back(rest.substr(start, i - start));
        }
    }

    std::vector<std::string_view> kept;
    for (std::size_t k = 0; k < words.size(); ++k) {
        std::string_view w = words[k];
        if (w == "--as" || w == "--actor" || w == "--pg") {
            ++k;
            continue;
        }
        if (starts_with(w, "--as=") || starts_with(w, "--actor=") || starts_with(w, "--pg=")) {
            continue;
        }
        kept.push_back(w);
    }
    if (kept.empty()) {
        return false;
    }

    if (family == "sprint") {
        out = format_with_args("nexus_sprint", kept);
        return true;
    }
    if (family == "fleet") {
        out = format_with_args("nexus_fleet", kept);
        return true;
    }
    if (family == "sandbox") {
        if (kept.size() != 1) {
            return false;
        }
        out = "nexus_sandbox {\"action\":" + detail::json_quote(kept[0]) + "}";
        return true;
    }
    if (family == "config") {
        out = "nexus_registry {\"args\":" + json_quote_array(kept, 0) + "}";
        return true;
    }
    return false;
}

std::string nexus_hints(std::string_view text) {
    if (text.find("nova-") == std::string_view::npos) {
        return std::string(text);
    }
    std::string out;
    out.reserve(text.size());
    std::size_t pos = 0;
    while (pos <= text.size()) {
        std::size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) {
            out += rewrite_line(text.substr(pos));
            break;
        }
        out += rewrite_line(text.substr(pos, nl - pos));
        out.push_back('\n');
        pos = nl + 1;
    }
    return out;
}

}  // namespace nexus::capabilities
