#include "harness_wake.h"

namespace nexus::app::drivers {
namespace {

// Where each UTF-8 character starts, and the end.
std::vector<std::size_t> character_starts(std::string_view text) {
    std::vector<std::size_t> at;
    at.reserve(text.size() + 1);
    for (std::size_t i = 0; i < text.size(); ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xc0) != 0x80) at.push_back(i);
    }
    at.push_back(text.size());
    return at;
}

bool space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

} // namespace

std::string wake_sentence_cut(std::string_view text, std::size_t limit) {
    const auto at = character_starts(text);
    if (at.size() - 1 <= limit) return std::string(text);
    const std::size_t end = at[limit];  // the first byte past the limit; there is one more character
    for (std::size_t i = end; i-- > 0;) {
        if ((text[i] == '.' || text[i] == '!' || text[i] == '?') && space(text[i + 1])) {
            return std::string(text.substr(0, i + 1));
        }
    }
    for (std::size_t i = end + 1; i-- > 1;) {
        if (text[i] != ' ' && text[i] != '\n') continue;
        std::size_t stop = i;
        while (stop > 0 && space(text[stop - 1])) --stop;
        if (stop > 0) return std::string(text.substr(0, stop));
        break;
    }
    return std::string(text.substr(0, end));
}

std::string wake_summary(const std::vector<std::string>& results, std::size_t count) {
    if (count == 0) return "Sub-agents finished.";
    std::string out = std::to_string(count) + (count == 1 ? " sub-agent" : " sub-agents") + " finished:";
    for (std::size_t i = 0; i < results.size() && i < kWakeMaxLines; ++i) {
        const std::string& said = results[i];
        out += "\n- ";
        if (character_starts(said).size() - 1 <= kWakeMaxChars) out += said;
        else out += wake_sentence_cut(said, kWakeMaxChars - 2) + " \xe2\x80\xa6";
    }
    return out;
}

} // namespace nexus::app::drivers
