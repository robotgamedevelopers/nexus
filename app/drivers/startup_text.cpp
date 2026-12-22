#include "startup_text.h"

#include "json.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <optional>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::drivers {
namespace {

// Python's bytes.decode("utf-8", errors="replace"): each maximal invalid subpart becomes U+FFFD.
std::string decode_utf8_replace(std::string_view in, bool* had_invalid = nullptr) {
    static constexpr char kReplacement[] = "\xEF\xBF\xBD";
    std::string out;
    out.reserve(in.size());
    std::size_t i = 0;
    const auto byte = [&](std::size_t k) { return static_cast<unsigned char>(in[k]); };
    while (i < in.size()) {
        const unsigned char c = byte(i);
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
            ++i;
            continue;
        }
        std::size_t need = 0;
        unsigned char lo = 0x80, hi = 0xBF;
        if (c >= 0xC2 && c <= 0xDF) {
            need = 1;
        } else if (c >= 0xE0 && c <= 0xEF) {
            need = 2;
            if (c == 0xE0) lo = 0xA0;
            if (c == 0xED) hi = 0x9F;
        } else if (c >= 0xF0 && c <= 0xF4) {
            need = 3;
            if (c == 0xF0) lo = 0x90;
            if (c == 0xF4) hi = 0x8F;
        } else {
            out += kReplacement;
            if (had_invalid != nullptr) *had_invalid = true;
            ++i;
            continue;
        }
        std::size_t k = 1;
        for (; k <= need && i + k < in.size(); ++k) {
            const unsigned char b = byte(i + k);
            const unsigned char l = k == 1 ? lo : 0x80;
            const unsigned char h = k == 1 ? hi : 0xBF;
            if (b < l || b > h) break;
        }
        if (k == need + 1) {
            out.append(in.substr(i, need + 1));
            i += need + 1;
        } else {
            out += kReplacement;  // the maximal subpart (the lead and the continuation bytes that fit) is one mark
            if (had_invalid != nullptr) *had_invalid = true;
            i += k;
        }
    }
    return out;
}

bool valid_utf8(std::string_view in) {
    bool invalid = false;
    (void)decode_utf8_replace(in, &invalid);
    return !invalid;
}

std::string rstrip_ws(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\n' || s.back() == '\r' ||
                          s.back() == '\v' || s.back() == '\f')) {
        s.pop_back();
    }
    return s;
}

#if !defined(_WIN32)
// Reads at most `limit` bytes from `fd`; false on a read error.
bool read_up_to(int fd, std::size_t limit, std::string& out) {
    out.clear();
    char buf[8192];
    while (out.size() < limit) {
        const std::size_t want = std::min(sizeof buf, limit - out.size());
        const ssize_t n = ::read(fd, buf, want);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) break;
        out.append(buf, static_cast<std::size_t>(n));
    }
    return true;
}

// ai_dirs.py _index: the index's text (cut) and its whole size; nullopt text with size 0 when there is none.
std::pair<std::optional<std::string>, std::uint64_t> read_index(const std::string& directory, std::size_t cap) {
    const int dir_fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir_fd < 0) return {std::nullopt, 0};
    const int fd = ::openat(dir_fd, std::string(kMemoryIndex).c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    ::close(dir_fd);
    if (fd < 0) return {std::nullopt, 0};
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        return {std::nullopt, 0};
    }
    std::string data;
    const bool ok = read_up_to(fd, cap + 1, data);
    ::close(fd);
    if (!ok) return {std::nullopt, 0};
    const auto size = static_cast<std::uint64_t>(st.st_size);
    if (data.find('\0') != std::string::npos) return {std::nullopt, size};
    if (data.size() > cap) {
        data.resize(cap);
        const auto nl = data.rfind('\n');
        data = nl == std::string::npos ? std::string() : data.substr(0, nl + 1);
    }
    return {decode_utf8_replace(data), std::max<std::uint64_t>(size, data.size())};
}
#endif

} // namespace

std::string memory_text(const std::string& directory, bool reachable, std::size_t cap) {
    const std::string index(kMemoryIndex);
    std::string out = "\n\nYour memory is the directory " + directory +
                      ". It is yours: the same on every account you run on and in every conversation, and nexus keeps "
                      "no other copy.";
    if (reachable) {
        out += " Read and write it by its full path with your shell and file tools; keep its index in " + index +
               " there, one line per note, and it is given to you here at the start of every conversation.";
    } else {
        out += " No tool of yours reaches it in this conversation, so its index below is all of it you have.";
    }
#if defined(_WIN32)
    out += " It has no " + index + " yet.";
    (void)cap;
#else
    const auto [text, size] = read_index(directory, cap);
    if (!text && size != 0) {
        out += " Its " + index + " is not text, so it is not shown.";
    } else if (!text) {
        out += " It has no " + index + " yet.";
    } else {
        out += " Its " + index + ", as it stood when this conversation began:\n\n" + rstrip_ws(*text);
        // Python compares the whole size with the encoded length of the (decoded) text shown.
        if (size > text->size()) {
            out += "\n\n[" + index + " was cut here at " + std::to_string(text->size()) + " of its " +
                   std::to_string(size) + " bytes; read the rest in " + directory + "/" + index + ".]";
        }
    }
#endif
    return out;
}

std::string project_agents_block(const std::string& project, std::size_t room) {
    if (project.empty()) return {};
    const std::string path = project + "/AGENTS.md";
    const std::string begin(kProjectAgentsBegin);
    const std::string end(kProjectAgentsEnd);
    auto noted = [&](const std::string& note) { return "\n\n" + begin + "\n" + note + "\n" + end + "\n"; };
#if defined(_WIN32)
    (void)room;
    (void)noted;
    return {};
#else
    const int dir_fd = ::open(project.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir_fd < 0) return {};
    const int fd = ::openat(dir_fd, "AGENTS.md", O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        const int err = errno;
        ::close(dir_fd);
        if (err == ENOENT) return {};
        return noted(path + " was not read (" + std::strerror(err) + "): it must be a regular file, not a link.");
    }
    struct stat st {};
    std::string note;
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1) {
        note = path + " was not read: it must be a regular file with one link.";
    } else {
        std::string data;
        const bool ok = read_up_to(fd, kMaxProjectAgents + 1, data);
        if (!ok || !valid_utf8(data)) {
            note = path + " was not read: it is not UTF-8 text.";
        } else {
            const std::string block =
                "\n\n" + begin + "\nThe project's rules, from " + path + ":\n\n" + data + "\n" + end + "\n";
            if (data.size() > kMaxProjectAgents || block.size() > room) {
                note = path + " is too large to give here whole (" + std::to_string(st.st_size) +
                       " bytes): read it there, with your file tools, before working in the project.";
            } else {
                ::close(fd);
                ::close(dir_fd);
                return block;
            }
        }
    }
    ::close(fd);
    ::close(dir_fd);
    return noted(note);
#endif
}

std::string launcher_startup_text(std::string_view committed, const std::string& project_dir) {
    std::string base(committed);
    while (!base.empty() && base.back() == '\n') base.pop_back();
    const std::size_t used = base.size();
    const std::size_t budget = kMaxStartupContext - kStartupMargin;
    const std::size_t room = used >= budget ? 0 : budget - used;
    std::string out = base + project_agents_block(project_dir, room);
    if (base.empty()) {
        std::size_t lead = 0;
        while (lead < out.size() && out[lead] == '\n') ++lead;
        out.erase(0, lead);
    }
    return out;
}

std::string with_session_open_instructions(Harness harness, const std::string& line, std::string_view instructions) {
    if (instructions.empty() || (harness != Harness::Codex && harness != Harness::Antigravity)) return line;
    JsonValue doc;
    if (!parse_json(line, doc).is_ok() || !doc.is_object()) return line;
    auto* root = doc.as_object_mut();
    auto it = root->find("params");
    if (it == root->end() || !it->second.is_object()) return line;
    auto* params = it->second.as_object_mut();
    if (harness == Harness::Codex) {
        const auto method = doc.get_str("method").value_or("");
        if (method != "thread/start" && method != "thread/resume") return line;
        (*params)["developerInstructions"] = std::string(instructions);
    } else {
        const auto method = doc.get_str("method").value_or("");
        if (method != "session/new" && method != "session/load") return line;
        JsonValue::Object append;
        append["append"] = std::string(instructions);
        JsonValue::Object agy;
        agy["systemPrompt"] = JsonValue(std::move(append));
        JsonValue::Object meta;
        meta["antigravity"] = JsonValue(std::move(agy));
        (*params)["_meta"] = JsonValue(std::move(meta));
    }
    return doc.dump();
}

std::string with_first_prompt_instructions(Harness harness, const std::string& line, std::string_view instructions) {
    if (instructions.empty() || !instructions_ride_first_prompt(harness)) return line;
    JsonValue doc;
    if (!parse_json(line, doc).is_ok() || !doc.is_object()) return line;
    auto* root = doc.as_object_mut();
    auto it = root->find("params");
    if (it == root->end() || !it->second.is_object()) return line;
    auto* params = it->second.as_object_mut();
    const auto method = doc.get_str("method").value_or("");
    const char* key = harness == Harness::Grok ? "prompt" : "input";
    if ((harness == Harness::Grok && method != "session/prompt") || (harness == Harness::Muse && method != "turn/start"))
        return line;
    auto parts_it = params->find(key);
    if (parts_it == params->end() || !parts_it->second.is_array()) return line;
    JsonValue::Object part;
    if (harness == Harness::Grok) {
        JsonValue::Object resource;
        resource["uri"] = "nexus://ai/startup";
        resource["mimeType"] = "text/plain";
        resource["text"] = std::string(instructions);
        part["type"] = "resource";
        part["resource"] = JsonValue(std::move(resource));
    } else {
        part["type"] = "text";
        part["text"] = std::string(instructions) + "\n\n";
    }
    auto& parts = std::get<JsonValue::Array>(parts_it->second.data);
    parts.insert(parts.begin(), JsonValue(std::move(part)));
    return doc.dump();
}

} // namespace nexus::app::drivers
