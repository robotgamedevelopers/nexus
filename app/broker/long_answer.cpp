#include "app/broker/long_answer.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <system_error>
#include <utility>

#include "app/broker/confined_io.h"
#include "app/broker/json.h"
#include "core/platform/platform.h"

namespace nexus::app::broker {

namespace {

constexpr std::string_view kFolderPrefix = ".nexus-spill-";  // housekeep.cpp's kSpillPrefix
constexpr std::string_view kExecExit = "SECRETS EXEC EXIT ";
constexpr std::size_t kLastLines = 8, kLastBytes = 1024;     // project_shell's, for a failed command

bool inside_a_letter(std::string_view text, std::size_t at) {
    return at < text.size() && (static_cast<unsigned char>(text[at]) & 0xC0u) == 0x80u;
}

std::string_view prefix(std::string_view text, std::size_t most) {
    if (text.size() <= most) return text;
    while (most > 0 && inside_a_letter(text, most)) --most;
    return text.substr(0, most);
}

std::string hint(std::string_view tool) {
    if (tool == "nexus_sprint") {
        return "Name one record: action show with args [<name>]; for the queue, action queue with args [\"--state\", <state>] "
               "or [\"--json\"] (nova-sprint help show, help queue).";
    }
    if (tool == "nexus_registry") {
        return "Read one record: args [<kind>, \"show\", <name>]; history takes --max <n> (nova-config help).";
    }
    if (tool == "nexus_config") return "Read one record: action \"<kind> show\" with name; history takes limit and since.";
    return "Ask for less: name one record, or use the verb's own filter or paging arguments (its help lists them).";
}

std::string kept_note(std::string_view tool, std::size_t full, std::size_t shown, const std::string& path) {
    const std::string cut = full > kLongAnswerFileBytes ? " (its first " + std::to_string(kLongAnswerFileBytes) +
                                                              " bytes: the file holds no more)"
                                                        : std::string();
    return "\n\n[Output too large for one answer: " + std::to_string(full) + " bytes, of which the first " +
           std::to_string(shown) + " are above. The whole output is in " + path + cut +
           ". Read it with your file-reading tool, or in your shell with sed -n '1,200p' '" + path + "' or grep. " +
           hint(tool) + "]";
}

std::string not_kept_note(std::string_view tool, std::size_t full, const std::string& why) {
    return "\n\n[Output too large for one answer: " + std::to_string(full) + " bytes; only its start is shown, " +
           std::to_string(kLongAnswerBytes) + " bytes with this note. The whole output could not be kept in a file for you: " +
           why + ". " + hint(tool) + "]";
}

// The end that is shown too, [from, to) of the text, without its last newlines; empty when none is.
struct End {
    std::size_t from = 0, to = 0;
};

End end_of(std::string_view text, std::string_view tool, bool failed) {
    std::size_t to = text.size();
    while (to > 0 && text[to - 1] == '\n') --to;
    if (to == 0) return {};
    std::size_t from = to;
    for (std::size_t lines = 0; from > 0 && lines < (failed ? kLastLines : 1u); ++lines) {
        const std::size_t nl = text.rfind('\n', from - 1);
        from = nl == std::string_view::npos ? 0 : nl;
    }
    if (from > 0) ++from;
    if (!failed && (tool != "nexus_secrets" || text.substr(from, kExecExit.size()) != kExecExit)) return {};
    if (to - from > kLastBytes) from = to - kLastBytes;
    while (from < to && inside_a_letter(text, from)) ++from;
    return {from, to};
}

}  // namespace

LongAnswerFiles::LongAnswerFiles(std::string work_dir, std::function<std::string()> suffix)
    : work_dir_(std::move(work_dir)), suffix_(std::move(suffix)) {}

bool LongAnswerFiles::write(std::string_view tool, std::string_view text, std::string& path, std::string& why) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!std::filesystem::path(work_dir_).is_absolute()) {
        why = "this driver has no work dir to keep it in";
        return false;
    }
    const std::string bytes(prefix(text, kLongAnswerFileBytes));
    std::string name = std::to_string(++count_) + "-";
    for (const char c : tool.substr(0, 64)) {
        const bool plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' ||
                           c == '.' || c == '-';
        name += plain ? c : '_';
    }
    name += ".txt";
    // Housekeeping took a quiet folder: a new one.
    if (!folder_.empty() && !confined_exists(root_, folder_)) {
        folder_.clear();
        files_.clear();
    }
    if (folder_.empty()) {
        std::error_code ec;
        root_ = std::filesystem::canonical(work_dir_, ec).string();
        if (ec) {
            why = "the work dir cannot be opened: " + ec.message();
            return false;
        }
        std::string end;
        if (suffix_) {
            end = suffix_();
        } else {
            unsigned char raw[6];
            if (const auto st = core::platform::random_bytes(raw, sizeof raw); !st.ok()) {
                why = st.what;
                return false;
            }
            char hex[3];
            for (const unsigned char b : raw) {
                std::snprintf(hex, sizeof hex, "%02x", static_cast<unsigned>(b));
                end += hex;
            }
        }
        const std::string folder = std::string(kFolderPrefix) + end;
        if (!confined_make_folder(root_, folder, why)) return false;
        folder_ = folder;
    }
    bool exists = false;
    if (!confined_create_new(root_, folder_ + "/.gitignore", "*\n", exists, why) && !exists) return false;
    const std::string rel = folder_ + "/" + name;
    if (!confined_create_new(root_, rel, bytes, exists, why)) return false;
    files_.push_back(rel);
    while (files_.size() > kLongAnswerFilesKept) {
        confined_remove_file(root_, files_.front());
        files_.pop_front();
    }
    path = root_ + "/" + rel;
    return true;
}

std::string fit_long_answer(std::string response, std::string_view tool, LongAnswerFiles* files, const std::string& why_none) {
    if (response.size() <= kLongAnswerBytes) return response;  // JSON is never shorter than the text in it
    JsonValue doc;
    std::string why;
    if (!parse_json(response, doc, why, false, std::numeric_limits<std::size_t>::max())) return response;
    JsonValue* result = doc.mutable_find("result");
    JsonValue* content = result != nullptr ? result->mutable_find("content") : nullptr;
    if (content == nullptr || !content->is_array() || content->array_val.empty()) return response;
    JsonValue* part = content->array_val[0].mutable_find("text");
    if (part == nullptr || !part->is_string() || part->string_val.size() <= kLongAnswerBytes) return response;
    const std::string& text = part->string_val;
    bool failed = false;
    result->get_bool("isError", failed);

    std::string path;
    bool kept = false;
    if (files != nullptr) kept = files->write(tool, text, path, why);
    else why = why_none;

    End end = end_of(text, tool, failed);
    const std::string label =
        end.from == end.to ? "" : failed ? "\n[" + std::string(tool) + ": the output's last lines]\n" : "\n";
    const std::size_t after = label.size() + (end.to - end.from);
    const std::string gone = kept ? std::string() : not_kept_note(tool, text.size(), why);
    const std::size_t note = (kept ? kept_note(tool, text.size(), 0, path).size() + 16u : gone.size()) + after;
    std::size_t room = note < kLongAnswerBytes ? kLongAnswerBytes - note : 0;
    if (kept) room = std::min(room, kLongAnswerHeadBytes);
    const std::string_view head = prefix(text, room);
    end.from = std::max(end.from, head.size());  // nothing twice
    std::string shown(head);
    shown += kept ? kept_note(tool, text.size(), head.size(), path) : gone;
    if (end.from < end.to) shown.append(label).append(text, end.from, end.to - end.from);
    part->string_val = std::move(shown);
    return dump_json(doc);
}

}  // namespace nexus::app::broker
