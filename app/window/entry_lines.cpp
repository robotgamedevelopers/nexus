#include "entry_lines.h"

#include <array>

namespace nexus::app::window {

namespace {

constexpr std::string_view kSwitchPrefix = "Switched to ";
constexpr std::string_view kMergingPrefix = "Merging ";
constexpr std::string_view kClosedPrefix = "Closed all: ";

bool starts_with(std::string_view s, std::string_view head) { return s.substr(0, head.size()) == head; }
bool ends_with(std::string_view s, std::string_view tail) {
    return s.size() >= tail.size() && s.substr(s.size() - tail.size()) == tail;
}

bool any_in(std::string_view text, const std::vector<std::string>& fragments) {
    for (const auto& fragment : fragments) {
        if (text.find(fragment) != std::string_view::npos) return true;
    }
    return false;
}

std::string_view trimmed(std::string_view s) {
    constexpr std::string_view kBlank = " \t\n\r\v\f";
    const auto from = s.find_first_not_of(kBlank);
    if (from == std::string_view::npos) return {};
    return s.substr(from, s.find_last_not_of(kBlank) - from + 1);
}

std::string_view last_path_component(std::string_view path) {
    const auto end = path.find_last_not_of("/\\");
    if (end == std::string_view::npos || path.empty() || path.front() == '{' || path.front() == '[') return {};
    path = path.substr(0, end + 1);
    return path.substr(path.find_last_of("/\\") + 1);
}

// The file a simple tail command reads, for display. The command is never interpreted or run.
std::string tail_filename(std::string_view command) {
    if (!starts_with(command, "tail ")) return {};
    std::string word, file;
    char quote = 0;
    bool skip_count = false;
    for (std::size_t i = 5; i <= command.size(); ++i) {
        const char c = i < command.size() ? command[i] : ' ';
        if (quote != 0 && c == quote) {
            quote = 0;
            continue;
        }
        if (quote == 0 && (c == '\'' || c == '"')) {
            quote = c;
            continue;
        }
        if (c == '\\' && quote != '\'' && i + 1 < command.size()) {
            word += command[++i];
            continue;
        }
        const bool stop = quote == 0 && (c == '|' || c == ';' || c == '&');
        if (quote != 0 || (!stop && c != ' ' && c != '\t')) {
            word += c;
            continue;
        }
        if (!word.empty()) {
            if (skip_count) {
                skip_count = false;
            } else if (word == "-n" || word == "-c") {
                skip_count = true;
            } else if (word[0] != '-') {
                if (!file.empty()) return {};
                file = std::string(last_path_component(word));
            }
            word.clear();
        }
        if (stop) break;
    }
    return quote != 0 ? std::string{} : file;
}

std::string filled_preview(std::string_view format, std::string_view detail) {
    const auto start = format.find('{');
    if (start == std::string_view::npos) return std::string(format);
    const auto field = format.substr(start);
    std::string value;
    if (field == "{filename}") {
        value = std::string(last_path_component(detail));
    } else if (field == "{tail_file}") {
        value = tail_filename(detail);
    } else if (field == "{selection}" && starts_with(detail, "select:")) {
        value = std::string(detail.substr(7));
    }
    auto label = std::string(format.substr(0, start));
    if (value.empty() && ends_with(label, " ")) label.pop_back();
    return label + value;
}

}  // namespace

bool EntryRules::operator==(const EntryRules& o) const {
    return show_tools == o.show_tools && show_notices == o.show_notices &&
           hidden_tool_prefixes == o.hidden_tool_prefixes && hidden_notice_fragments == o.hidden_notice_fragments &&
           hides_tools == o.hides_tools && hides_bus == o.hides_bus && hides_notices == o.hides_notices &&
           hide_mode_fragments == o.hide_mode_fragments && folds_peer_talk == o.folds_peer_talk;
}

std::string_view switch_line(const Entry& e) {
    const std::string_view text = e.text;
    if (e.kind != EntryKind::CommandNotice || e.account_email_end < kSwitchPrefix.size() ||
        e.account_email_end > text.size() || !starts_with(text, kSwitchPrefix)) {
        return {};
    }
    return e.account_email_end > kSwitchPrefix.size() ? text.substr(0, e.account_email_end) : text;
}

BusLine bus_line(std::string_view text) {
    const auto separator = text.find('\n');
    if (separator == std::string_view::npos) return {{}, text};
    return {text.substr(0, separator), text.substr(separator + 1)};
}

MergeMarker merge_marker(std::string_view text) {
    const bool closed = starts_with(text, kClosedPrefix);
    if ((!closed && !starts_with(text, kMergingPrefix)) || !ends_with(text, ".")) return MergeMarker::None;
    const std::size_t from = closed ? kClosedPrefix.size() : kMergingPrefix.size();
    if (text.size() <= from + 1) return MergeMarker::None;
    text = text.substr(from, text.size() - from - 1);
    while (!text.empty()) {
        const auto comma = text.find(", ");
        const auto one = text.substr(0, comma);
        if (one.empty() || one.find_first_of(" \n") != std::string_view::npos || one.find('.') == std::string_view::npos) {
            return MergeMarker::None;
        }
        if (comma == std::string_view::npos) break;
        text = text.substr(comma + 2);
    }
    return closed ? MergeMarker::ClosedAll : MergeMarker::Merging;
}

bool asks_question(std::string_view reply) {
    std::string_view line = trimmed(reply);
    if (const auto newline = line.find_last_of('\n'); newline != std::string_view::npos) {
        line = trimmed(line.substr(newline + 1));
    }
    // Closing Markdown emphasis, code spans, quotes and brackets after the question mark: "**Shall I?**", "(ok?)".
    constexpr std::array<std::string_view, 11> closers{"**", "__", "*", "_", "`", "\"", "'", ")", "]",
                                                       "\xE2\x80\x9D", "\xE2\x80\x99"};
    for (bool again = true; again && !line.empty();) {
        again = false;
        for (const std::string_view c : closers) {
            if (ends_with(line, c)) {
                line = trimmed(line.substr(0, line.size() - c.size()));
                again = true;
                break;
            }
        }
    }
    return ends_with(line, "?") || ends_with(line, "\xEF\xBC\x9F");
}

PeerTalk peer_talk(const std::vector<Entry>& entries, std::size_t count, std::size_t i, bool busy, bool growing_peer) {
    const Entry& e = entries[i];
    if (e.kind != EntryKind::Ai || !asks_question(e.text)) return PeerTalk::Hidden;
    // It ends its turn: another AI's message (a turn of its own), or anything that is not peer talk, comes next; or
    // nothing does, and the AI is not working on.
    if (i + 1 < count) {
        return entries[i + 1].kind == EntryKind::Bus || !entries[i + 1].peer ? PeerTalk::Ask : PeerTalk::Hidden;
    }
    return busy || growing_peer ? PeerTalk::Undecided : PeerTalk::Ask;
}

bool entry_hidden(const Entry& e, const EntryRules& rules, bool hide) {
    // An account switch shows whatever the rules hide.
    if (!switch_line(e).empty()) return false;
    const bool notice = e.kind == EntryKind::CommandNotice;
    if (hide && !e.compaction && !e.answer) {
        if (e.kind == EntryKind::Tool && rules.hides_tools) return true;
        if (e.kind == EntryKind::Bus && rules.hides_bus) return true;
        if (notice && (rules.hides_notices || any_in(e.text, rules.hide_mode_fragments))) return true;
    }
    if (e.kind == EntryKind::Tool) {
        if (!rules.show_tools) return true;
        for (const auto& prefix : rules.hidden_tool_prefixes) {
            if (starts_with(e.text, prefix)) return true;
        }
    }
    return notice && (!rules.show_notices || any_in(e.text, rules.hidden_notice_fragments));
}

ToolLine tool_line(std::string_view text) {
    const auto separator = text.find(": ");
    if (separator == std::string_view::npos) return {text, {}, false};
    return {text.substr(0, separator), text.substr(separator + 2), true};
}

std::string tool_label(std::string_view text, const ToolWords& previews, const ToolWords& prompts) {
    const ToolLine line = tool_line(text);
    if (line.named) {
        if (const auto preview = previews.find(line.tool); preview != previews.end()) {
            return filled_preview(preview->second, line.detail);
        }
        if (const auto prompt = prompts.find(line.tool); prompt != prompts.end()) {
            return prompt->second + std::string(line.detail);
        }
    }
    return std::string(text);
}

std::string_view trimmed_line(std::string_view line) {
    const auto start = line.find_first_not_of(" \t\r\n");
    return start == std::string_view::npos ? std::string_view{}
                                           : line.substr(start, line.find_last_not_of(" \t\r\n") - start + 1);
}

bool is_cost_report(std::string_view source) {
    return starts_with(trimmed_line(source), "Total cost:") &&
           source.find("Total duration (API):") != std::string_view::npos;
}

bool answers_usage(const std::vector<Entry>& entries, std::size_t i) {
    if (i > entries.size()) return false;
    while (i != 0 && entries[i - 1].kind == EntryKind::Tool) --i;
    return i != 0 && entries[i - 1].kind == EntryKind::Person && trimmed_line(entries[i - 1].text) == "/usage";
}

}  // namespace nexus::app::window
