#include "hints.hpp"
#include "json.hpp"

#include <cctype>
#include <vector>

namespace nexus::sprint_tool {

const char* const kUnseenUpstreamFix =
    "your pushes are not waking you: run your bus hook under your harness's wake tool (nova-sprint help playbook coordinator)";

const char* const kUnseenNexusFix =
    "nexus keeps your bus hook and shows you each NEEDS YOU as a turn, so nothing is missing from your wake: "
    "these judgements wait for your answer. nexus_sprint next lists them; nexus_sprint judge <id> <choice> --reason <why> answers one";

namespace {

bool starts_with(const std::string& s, const char* prefix) {
    const std::size_t n = std::char_traits<char>::length(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

std::vector<std::string> split_fields(const std::string& s) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        if (i >= s.size()) break;
        const std::size_t start = i;
        while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        out.push_back(s.substr(start, i - start));
    }
    return out;
}

std::string rewrite_hint_line(const std::string& line) {
    // Match (^|[ (;,])((?:next|run): )nova-(sprint|sandbox|fleet|config) ([^\n]*)$
    // Find the first occurrence (leftmost, matching Go regexp).
    for (std::size_t pos = 0; pos < line.size(); ++pos) {
        std::size_t kw = pos;
        if (pos > 0) {
            const char prev = line[pos - 1];
            if (prev != ' ' && prev != '(' && prev != ';' && prev != ',') continue;
        }
        std::string label;
        if (line.compare(kw, 6, "next: ") == 0) {
            label = "next: ";
        } else if (line.compare(kw, 5, "run: ") == 0) {
            label = "run: ";
        } else {
            continue;
        }
        const std::size_t after_label = kw + label.size();
        if (line.compare(after_label, 5, "nova-") != 0) continue;
        const std::size_t fam_start = after_label + 5;
        const std::size_t sp = line.find(' ', fam_start);
        if (sp == std::string::npos) continue;
        const std::string fam = line.substr(fam_start, sp - fam_start);
        if (fam != "sprint" && fam != "sandbox" && fam != "fleet" && fam != "config") continue;
        const std::string rest = line.substr(sp + 1);
        std::string call;
        if (!hint_call(fam, rest, call)) continue;
        return line.substr(0, kw) + label + call;
    }
    return line;
}

std::string rewrite_unseen_line(const std::string& line) {
    // Match ^(UNSEEN [0-9]+ judgements open, oldest [^:\n]+: )<kUnseenUpstreamFix>$
    static const char* const kPrefix = "UNSEEN ";
    static const char* const kMid = " judgements open, oldest ";
    if (!starts_with(line, kPrefix)) return line;
    std::size_t p = std::char_traits<char>::length(kPrefix);
    const std::size_t dig_start = p;
    while (p < line.size() && std::isdigit(static_cast<unsigned char>(line[p]))) ++p;
    if (p == dig_start) return line;
    const std::size_t mid_len = std::char_traits<char>::length(kMid);
    if (line.compare(p, mid_len, kMid) != 0) return line;
    p += mid_len;
    const std::size_t colon = line.find(':', p);
    if (colon == std::string::npos || colon == p) return line;
    if (colon + 2 > line.size() || line[colon + 1] != ' ') return line;
    const std::size_t fix_pos = colon + 2;
    if (line.compare(fix_pos, std::string::npos, kUnseenUpstreamFix) != 0) return line;
    return line.substr(0, fix_pos) + kUnseenNexusFix;
}

}  // namespace

bool hint_call(const std::string& family, const std::string& rest, std::string& out) {
    if (rest.find_first_of("|;&$`'\"\\") != std::string::npos) return false;
    const std::vector<std::string> words = split_fields(rest);
    std::vector<std::string> kept;
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (words[i] == "--as" || words[i] == "--actor" || words[i] == "--pg") {
            ++i;
            continue;
        }
        if (starts_with(words[i], "--as=") || starts_with(words[i], "--actor=") || starts_with(words[i], "--pg=")) {
            continue;
        }
        kept.push_back(words[i]);
    }
    if (kept.empty()) return false;
    auto with_args = [&](const std::string& tool) {
        std::string s = "{\"action\":" + json_quote(kept[0]);
        if (kept.size() > 1) {
            std::vector<std::string> rest_args(kept.begin() + 1, kept.end());
            s += ",\"args\":" + json_quote_array(rest_args);
        }
        return tool + " " + s + "}";
    };
    if (family == "sprint") {
        out = with_args("nexus_sprint");
        return true;
    }
    if (family == "fleet") {
        out = with_args("nexus_fleet");
        return true;
    }
    if (family == "sandbox") {
        if (kept.size() != 1) return false;
        out = "nexus_sandbox {\"action\":" + json_quote(kept[0]) + "}";
        return true;
    }
    if (family == "config") {
        out = "nexus_registry {\"args\":" + json_quote_array(kept) + "}";
        return true;
    }
    return false;
}

std::string nexus_hints(const std::string& text) {
    if (text.find("nova-") == std::string::npos) return text;
    std::string out;
    out.reserve(text.size());
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t nl = text.find('\n', start);
        if (nl == std::string::npos) {
            out += rewrite_hint_line(text.substr(start));
            break;
        }
        out += rewrite_hint_line(text.substr(start, nl - start));
        out.push_back('\n');
        start = nl + 1;
    }
    return out;
}

std::string in_nexus(const std::string& raw) {
    std::string out = nexus_hints(raw);
    if (out.find(kUnseenUpstreamFix) == std::string::npos) return out;
    std::string res;
    res.reserve(out.size() + 128);
    std::size_t start = 0;
    while (start <= out.size()) {
        const std::size_t nl = out.find('\n', start);
        if (nl == std::string::npos) {
            res += rewrite_unseen_line(out.substr(start));
            break;
        }
        res += rewrite_unseen_line(out.substr(start, nl - start));
        res.push_back('\n');
        start = nl + 1;
    }
    return res;
}

}  // namespace nexus::sprint_tool
