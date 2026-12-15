#include "kept_drafts.h"

#include <algorithm>
#include <charconv>
#include <map>
#include <string_view>

namespace nexus::app::application {
namespace {

using core::platform::Code;
using core::platform::Status;
using Key = std::pair<std::string, std::string>;
using Drafts = std::map<Key, std::string>;

constexpr std::string_view kHeader = "nexus kept drafts 2\n";
constexpr std::string_view kPrefix = "draft ";
constexpr std::size_t kFileLimit = 64 * 1024 * 1024;

bool valid_key(std::string_view server, std::string_view ai) {
    if (server.empty() || server.size() > 255 || ai.empty() || ai.size() > 64 ||
        ai.front() == '.' || ai.front() == '-') {
        return false;
    }
    return std::none_of(server.begin(), server.end(), [](unsigned char c) {
        return c <= ' ' || c == 0x7f;
    }) && std::all_of(ai.begin(), ai.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
    });
}

bool decode(std::string_view data, Drafts& drafts) {
    if (data.substr(0, kHeader.size()) != kHeader) return false;
    data.remove_prefix(kHeader.size());
    while (!data.empty()) {
        const auto eol = data.find('\n');
        if (eol == std::string_view::npos || data.substr(0, kPrefix.size()) != kPrefix) return false;
        const auto fields = data.substr(kPrefix.size(), eol - kPrefix.size());
        const auto first = fields.find(' ');
        const auto last = fields.rfind(' ');
        if (first == std::string_view::npos || first == last) return false;
        const auto server = fields.substr(0, first);
        const auto ai = fields.substr(first + 1, last - first - 1);
        const auto digits = fields.substr(last + 1);
        if (!valid_key(server, ai) || digits.empty() || digits.size() > 12) return false;
        std::size_t size = 0;
        const auto end = digits.data() + digits.size();
        const auto parsed = std::from_chars(digits.data(), end, size);
        if (parsed.ec != std::errc{} || parsed.ptr != end) return false;
        data.remove_prefix(eol + 1);
        if (size >= data.size() || data[size] != '\n') return false;
        if (!drafts.emplace(Key{server, ai}, data.substr(0, size)).second) return false;
        data.remove_prefix(size + 1);
    }
    return true;
}

Status load(const std::string& path, Drafts& drafts) {
    std::string bytes;
    auto status = core::platform::read_file(path, kFileLimit, bytes);
    if (status.code == Code::not_found) return {};
    if (!status.ok()) return status;
    if (!decode(bytes, drafts)) return {Code::invalid, 0, "invalid kept drafts file: " + path};
    return {};
}

}  // namespace

Status KeptDrafts::read(const std::string& server, const std::string& ai, std::string& text) const {
    if (path_.empty() || !valid_key(server, ai)) return {Code::invalid, 0, "invalid kept draft location or key"};
    Drafts drafts;
    auto status = load(path_, drafts);
    if (!status.ok()) return status;
    const auto it = drafts.find({server, ai});
    text = it == drafts.end() ? std::string{} : std::move(it->second);
    return {};
}

Status KeptDrafts::keep(const std::string& server, const std::string& ai, const std::string& text) const {
    return update(server, ai, text, false);
}

Status KeptDrafts::acknowledge(const std::string& server, const std::string& ai, const std::string& text) const {
    return update(server, ai, text, true);
}

Status KeptDrafts::update(const std::string& server, const std::string& ai,
                          const std::string& text, bool remove) const {
    if (path_.empty() || !valid_key(server, ai)) return {Code::invalid, 0, "invalid kept draft location or key"};
    if (text.empty()) return {};
    if (text.size() > kFileLimit) return {Code::too_long, 0, "kept draft exceeds file limit"};

    const auto lock_path = path_.size() >= 4 && path_.compare(path_.size() - 4, 4, ".txt") == 0
        ? path_.substr(0, path_.size() - 4) + ".lock" : path_ + ".lock";
    core::platform::Lock lock;
    auto status = core::platform::Lock::try_acquire(lock_path, lock);
    if (!status.ok()) return status;

    Drafts drafts;
    status = load(path_, drafts);
    if (!status.ok()) return status;

    const Key key{server, ai};
    auto it = drafts.find(key);
    if (remove) {
        if (it == drafts.end() || it->second != text) return {};
        drafts.erase(it);
    } else if (it == drafts.end()) {
        drafts.emplace(key, text);
    } else if (it->second != text) {
        constexpr std::string_view separator = "\n\n";
        if (it->second.size() + text.size() + separator.size() >= kFileLimit) {
            return {Code::too_long, 0, "merged kept draft exceeds file limit"};
        }
        it->second.append(separator);
        it->second.append(text);
    } else {
        return {};
    }

    std::string bytes(kHeader);
    for (const auto& [key, draft] : drafts) {
        bytes.append(kPrefix).append(key.first).append(" ").append(key.second).append(" ");
        bytes.append(std::to_string(draft.size())).append("\n");
        if (bytes.size() >= kFileLimit || draft.size() >= kFileLimit - bytes.size()) {
            return {Code::too_long, 0, "kept drafts file exceeds limit"};
        }
        bytes.append(draft).append("\n");
    }
    return core::platform::durable_replace(path_, bytes.data(), bytes.size());
}

}  // namespace nexus::app::application
