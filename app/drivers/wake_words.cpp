#include "wake_words.h"

namespace nexus::app::drivers::wake_words {

namespace {

bool starts_character(char c) { return (static_cast<unsigned char>(c) & 0xc0) != 0x80; }
bool blank(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; }

// The byte length of the first `limit` characters, or the whole when there are no more.
std::size_t bytes_of(std::string_view text, std::size_t limit) {
    std::size_t seen = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (starts_character(text[i]) && seen++ == limit) return i;
    }
    return text.size();
}

}  // namespace

std::string sentence_cut(std::string_view text, std::size_t limit) {
    const std::size_t cut = bytes_of(text, limit);
    if (cut == text.size()) return std::string(text);
    for (std::size_t i = cut; i-- > 0;) {
        const char c = text[i];
        if ((c == '.' || c == '!' || c == '?') && (i + 1 == text.size() || blank(text[i + 1])))
            return std::string(text.substr(0, i + 1));
    }
    for (std::size_t i = cut + 1; i-- > 0;) {
        if (text[i] != ' ' && text[i] != '\n') continue;
        std::size_t end = i;
        while (end > 0 && blank(text[end - 1])) --end;
        if (end > 0) return std::string(text.substr(0, end));
        break;
    }
    return std::string(text.substr(0, cut));
}

std::string woke(const std::vector<std::string>& results) {
    if (results.empty()) return std::string(kEmpty);
    std::string out = std::to_string(results.size()) + (results.size() == 1 ? " sub-agent" : " sub-agents") + " finished:\n";
    for (std::size_t i = 0; i < results.size() && i < kMaxLines; ++i) {
        const std::string& r = results[i];
        if (i) out += '\n';
        out += "- ";
        out += bytes_of(r, kMaxChars) == r.size() ? r : sentence_cut(r, kMaxChars - 2) + " \xE2\x80\xA6";
    }
    return out;
}

std::string codex_results(const std::vector<std::pair<std::string, std::string>>& results) {
    std::string given;
    for (const auto& [path, text] : results) {
        if (!given.empty()) given += "\n\n";
        given += "Sub-agent " + path + " finished. Its result:\n" + text;
    }
    return std::string(kCodexIntro) + "\n\n" + sentence_cut(given, kMaxResultChars);
}

}  // namespace nexus::app::drivers::wake_words
