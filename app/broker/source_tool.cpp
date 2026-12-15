// nexus application, layer A7: nexus_source (source_tool.h). Each step mirrors v1's _resolve, _about, _list, _read,
// _files and _grep in drivers/rpc/nexus_rpc/house_tool.py, so every refusal and answer reads as v1's did.
#include "app/broker/source_tool.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

#include "app/broker/source_regex.h"

namespace nexus::app::broker {

const char* const kSourceToolDescription =
    "Read the source of the nexus build that is running you: the exact files it was built from. about says which "
    "build, version and commit, and where to start; list a directory, read a file (numbered lines), or grep with a "
    "regular expression. Paths are relative to the repository root.";

const char* const kSourceToolSchema =
    R"j({"type":"object","properties":{"action":{"type":"string","enum":["about","list","read","grep"]},)j"
    R"j("path":{"type":"string","maxLength":4096,"description":"A file or directory relative to the repository root; empty for the root"},)j"
    R"j("offset":{"type":"integer","minimum":1,"description":"read: the first line, from 1 (default 1)"},)j"
    R"j("limit":{"type":"integer","minimum":1,"maximum":2000,"description":"read: how many lines (default 400, at most 2000)"},)j"
    R"j("pattern":{"type":"string","minLength":1,"maxLength":4096,"description":"grep: the regular expression to search each line for"}},)j"
    R"j("required":["action"],"additionalProperties":false})j";

namespace {

namespace fs = std::filesystem;

constexpr const char* kStart = "docs/the-code-that-runs-you.md";
constexpr std::int64_t kReadDefault = 400;
constexpr std::int64_t kReadMax = 2000;
constexpr std::size_t kOutputMax = 1u << 20;   // bytes of output, at most
constexpr std::size_t kGrepMatches = 200;
constexpr std::size_t kGrepLine = 300;         // code points of a matching line shown
constexpr std::uintmax_t kGrepFileMax = 4u << 20;  // a larger file is skipped
constexpr std::size_t kSniff = 8192;           // a NUL in this many first bytes: binary

// One line saying why, to the AI.
struct Refused : std::runtime_error {
    using std::runtime_error::runtime_error;
};
// The source could not be read (v1's OSError): its cause.
struct ReadFailed : std::runtime_error {
    using std::runtime_error::runtime_error;
};

[[noreturn]] void read_failed(const std::error_code& ec) { throw ReadFailed(ec.message()); }

std::string q(const std::string& s) { return "\"" + s + "\""; }

std::string join(const std::vector<std::string>& lines) {
    std::string out;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i) out += '\n';
        out += lines[i];
    }
    return out;
}

// The real path of the source folder, which may itself be reached through a link (macOS's /var is /private/var).
std::string real_root(const std::string& source) {
    std::error_code ec;
    const fs::path real = fs::canonical(fs::path(source), ec);
    if (ec || source.empty())
        throw Refused("The source folder of the build serving you is gone; the server may have moved on to another build.");
    return real.string();
}

bool path_is_absolute(const std::string& path) {
    return (!path.empty() && (path[0] == '/' || path[0] == '\\')) || fs::path(path).is_absolute();
}

bool holds_dotdot(const std::string& path) {
    std::size_t start = 0;
    for (std::size_t i = 0; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/' || path[i] == '\\') {
            if (path.compare(start, i - start, "..") == 0 && i - start == 2) return true;
            start = i + 1;
        }
    }
    return false;
}

// (the real path, its path relative to the source) for `path`, or Refused: absolute, holding "..", leading outside
// the source by a link, or not there.
std::pair<std::string, std::string> resolve(const std::string& root, const std::string& path) {
    if (path_is_absolute(path))
        throw Refused("Refused: " + q(path) + " is an absolute path; give a path relative to the repository root.");
    if (holds_dotdot(path))
        throw Refused("Refused: " + q(path) +
                      " holds \"..\"; give a path inside the source, relative to the repository root.");
    std::error_code ec;
    const fs::path real_path = fs::canonical(fs::path(root) / fs::path(path), ec);
    if (ec) throw Refused(q(path) + " is not in the source; list its directory to see what is.");
    std::string real = real_path.string();
    const char sep = static_cast<char>(fs::path::preferred_separator);
    if (real != root && real.compare(0, root.size() + 1, root + sep) != 0)
        throw Refused("Refused: " + q(path) + " leads outside the source.");
    std::string rel = real == root ? std::string() : real.substr(root.size() + 1);
    std::replace(rel.begin(), rel.end(), sep, '/');
    return {real, rel};
}

bool is_dir(const std::string& real) {
    std::error_code ec;
    const bool d = fs::is_directory(fs::path(real), ec);
    if (ec && ec != std::errc::no_such_file_or_directory) read_failed(ec);
    return d;
}

std::string read_whole(const std::string& file) {
    errno = 0;
    std::ifstream in(fs::path(file), std::ios::binary);
    if (!in) read_failed(std::error_code(errno != 0 ? errno : EIO, std::generic_category()));
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) read_failed(std::make_error_code(std::errc::io_error));
    return data;
}

bool binary(const std::string& data) { return data.find('\0') < std::min(data.size(), kSniff); }

// The file's lines as code points, without their ends (a final newline ends the last line; a CR before LF is
// dropped), each invalid UTF-8 sequence read as U+FFFD.
std::vector<std::u32string> lines_of(const std::string& data) {
    std::vector<std::u32string> out;
    std::size_t start = 0;
    while (start <= data.size()) {
        std::size_t nl = data.find('\n', start);
        if (nl == std::string::npos) nl = data.size();
        out.push_back(source_regex::decode_utf8(std::string_view(data).substr(start, nl - start)));
        start = nl + 1;
    }
    if (!out.empty() && out.back().empty()) out.pop_back();
    for (auto& l : out)
        if (!l.empty() && l.back() == U'\r') l.pop_back();
    return out;
}

// Python's str.strip(): the whitespace at both ends.
std::string strip(const std::string& s) {
    const char* ws = " \t\n\r\f\v";
    const std::size_t a = s.find_first_not_of(ws);
    if (a == std::string::npos) return {};
    return s.substr(a, s.find_last_not_of(ws) - a + 1);
}

std::string about(const std::string& root, const SourceBinding& binding) {
    std::ifstream in(fs::path(root) / "NEXUS-SOURCE", std::ios::binary);
    if (!in) throw Refused("The source has no NEXUS-SOURCE file, so it cannot say which commit it was built from.");
    std::vector<std::pair<std::string, std::string>> told;
    auto get = [&](const std::string& key) -> const std::string* {
        for (const auto& kv : told)
            if (kv.first == key) return &kv.second;
        return nullptr;
    };
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = strip(line);
        const std::size_t sp = t.find(' ');
        const std::string key = sp == std::string::npos ? t : t.substr(0, sp);
        const std::string value = sp == std::string::npos ? std::string() : strip(t.substr(sp + 1));
        if ((key == "commit" || key == "changes" || key == "version" || key == "files") && get(key) == nullptr)
            told.emplace_back(key, value);
    }
    auto or_unknown = [&](const std::string& key) {
        const std::string* v = get(key);
        return v != nullptr ? *v : std::string("unknown");
    };
    // v1: build or "unknown"; version from the server, else NEXUS-SOURCE's when not empty, else "unknown".
    const std::string* told_version = get("version");
    const std::string version = !binding.version.empty()                           ? binding.version
                                : told_version != nullptr && !told_version->empty() ? *told_version
                                                                                    : std::string("unknown");
    return join({"build: " + (binding.build.empty() ? std::string("unknown") : binding.build),
                 "version: " + version,
                 "commit: " + or_unknown("commit"), "changes: " + or_unknown("changes"),
                 "files: " + or_unknown("files"), std::string("Start at ") + kStart});
}

// A directory's entries in name order: (name, whether it is a directory itself, never through a link).
std::vector<std::pair<std::string, bool>> entries_of(const std::string& dir) {
    std::vector<std::pair<std::string, bool>> out;
    std::error_code ec;
    fs::directory_iterator it(fs::path(dir), ec);
    if (ec) read_failed(ec);
    for (; it != fs::directory_iterator(); it.increment(ec)) {
        if (ec) read_failed(ec);
        std::error_code sec;
        const fs::file_status st = it->symlink_status(sec);
        out.emplace_back(it->path().filename().string(), !sec && st.type() == fs::file_type::directory);
    }
    if (ec) read_failed(ec);
    std::sort(out.begin(), out.end());
    return out;
}

std::string list(const std::string& root, const std::string& path) {
    const auto [real, rel] = resolve(root, path);
    if (!is_dir(real)) throw Refused(q(rel) + " is a file; read it with action read.");
    std::vector<std::string> out;
    std::size_t size = 0;
    for (const auto& [name, dir] : entries_of(real)) {
        const std::string shown = name + (dir ? "/" : "");
        size += shown.size() + 1;
        if (size > kOutputMax) {
            out.emplace_back("(cut at 1 MiB; list a directory below this one)");
            break;
        }
        out.push_back(shown);
    }
    return out.empty() ? "(empty directory)" : join(out);
}

std::string read(const std::string& root, const std::string& path, std::int64_t offset, std::int64_t limit) {
    if (path.empty()) throw Refused("read needs a path to a file, relative to the repository root.");
    if (limit > kReadMax) throw Refused("limit is at most " + std::to_string(kReadMax) + " lines.");
    const auto [real, rel] = resolve(root, path);
    if (is_dir(real)) throw Refused(q(rel) + " is a directory; list it with action list.");
    const std::string data = read_whole(real);
    if (binary(data)) throw Refused(q(rel) + " is binary; only text files are read.");
    const auto lines = lines_of(data);
    if (lines.empty()) return "(empty file)";
    const auto count = static_cast<std::int64_t>(lines.size());
    if (offset > count)
        throw Refused(q(rel) + " has " + std::to_string(count) + " lines; offset " + std::to_string(offset) +
                      " is past its end.");
    std::vector<std::string> out;
    std::size_t size = 0;
    std::int64_t last = offset - 1;
    const std::int64_t end = std::min(offset + limit, count + 1);
    for (std::int64_t n = offset; n < end; ++n) {
        std::string number = std::to_string(n);
        if (number.size() < 6) number.insert(0, 6 - number.size(), ' ');
        std::string row = number + "\t" + source_regex::encode_utf8(lines[static_cast<std::size_t>(n - 1)]);
        size += row.size() + 1;
        if (size > kOutputMax - 100) break;
        out.push_back(std::move(row));
        last = n;
    }
    if (out.empty())
        throw Refused("Line " + std::to_string(offset) + " of " + q(rel) +
                      " is longer than 1 MiB; grep for what you need in it.");
    if (last < count)
        out.push_back("(lines " + std::to_string(offset) + "-" + std::to_string(last) + " of " +
                      std::to_string(count) + "; read on with offset " + std::to_string(last + 1) + ")");
    return join(out);
}

// Every regular file under real (itself, if a file), depth first in name order, never through a link.
void files(const std::string& real, const std::string& rel, std::vector<std::pair<std::string, std::string>>& out) {
    if (!is_dir(real)) {
        out.emplace_back(real, rel);
        return;
    }
    for (const auto& [name, dir] : entries_of(real)) {
        const std::string child = rel.empty() ? name : rel + "/" + name;
        const std::string path = (fs::path(real) / name).string();
        if (dir) {
            files(path, child, out);
        } else {
            std::error_code ec;
            if (fs::symlink_status(fs::path(path), ec).type() == fs::file_type::regular && !ec)
                out.emplace_back(path, child);
        }
    }
}

std::string cut(const std::u32string& line) {
    if (line.size() <= kGrepLine) return source_regex::encode_utf8(line);
    return source_regex::encode_utf8(line.substr(0, kGrepLine)) + "\xE2\x80\xA6";  // …
}

std::string grep(const std::string& root, const std::string& pattern, const std::string& path) {
    if (pattern.empty()) throw Refused("grep needs a pattern (a regular expression).");
    source_regex::Regex regex;
    std::string why;
    if (!regex.compile(pattern, why)) throw Refused("The pattern is not a regular expression: " + why);
    const auto [real, rel] = resolve(root, path);
    std::vector<std::pair<std::string, std::string>> all;
    files(real, rel, all);
    std::vector<std::string> out;
    std::size_t skipped = 0;
    bool more = false;
    for (const auto& [file, name] : all) {
        std::error_code ec;
        const std::uintmax_t size = fs::file_size(fs::path(file), ec);
        if (ec || size > kGrepFileMax) {
            ++skipped;
            continue;
        }
        std::string data;
        try {
            data = read_whole(file);
        } catch (const ReadFailed&) {
            ++skipped;
            continue;
        }
        if (binary(data)) {
            ++skipped;
            continue;
        }
        const auto lines = lines_of(data);
        for (std::size_t n = 0; n < lines.size(); ++n) {
            if (!regex.search(lines[n])) continue;
            if (out.size() == kGrepMatches) {
                more = true;
                break;
            }
            out.push_back(name + ":" + std::to_string(n + 1) + ": " + cut(lines[n]));
        }
        if (more) {
            out.push_back("(stopped at " + std::to_string(kGrepMatches) + " matches; narrow the pattern or the path)");
            break;
        }
    }
    if (out.empty()) out.emplace_back("No matches.");
    if (skipped)
        out.push_back("(" + std::to_string(skipped) + (skipped == 1 ? " file" : " files") +
                      " skipped: over 4 MiB, or binary)");
    return join(out);
}

// A whole number from 1, as v1 asks of offset and limit (a JSON integer; never a bool or a fraction).
bool whole(const JsonValue* v, std::int64_t fallback, std::int64_t& out) {
    if (v == nullptr) {
        out = fallback;
        return true;
    }
    if (!v->is_int() || v->int_val < 1) return false;
    out = v->int_val;
    return true;
}

}  // namespace

BrokerInfraResult handle_source(const CallerContext& caller, const SourceBinding& binding, const JsonValue& args) {
    BrokerInfraResult res;
    res.capability = "source.read";
    res.domain = caller.access_domain();
    const JsonValue* action_v = args.find("action");
    res.action = action_v != nullptr && action_v->is_string() ? action_v->string_val : std::string();
    try {
        const std::string root = real_root(binding.source);
        std::string path;
        if (const JsonValue* p = args.find("path"); p != nullptr && !p->is_null()) {
            if (!p->is_string()) throw Refused("path is text, relative to the repository root.");
            path = p->string_val;
        }
        res.target = path;
        const std::string action = action_v == nullptr ? std::string()
                                   : action_v->is_string() ? action_v->string_val
                                                           : dump_json(*action_v);
        if (action_v != nullptr && action_v->is_string() && action == "about") {
            res.text = about(root, binding);
        } else if (action_v != nullptr && action_v->is_string() && action == "list") {
            res.text = list(root, path);
        } else if (action_v != nullptr && action_v->is_string() && action == "read") {
            std::int64_t offset = 1, limit = kReadDefault;
            if (!whole(args.find("offset"), 1, offset) || !whole(args.find("limit"), kReadDefault, limit))
                throw Refused("offset and limit are whole numbers from 1.");
            res.text = read(root, path, offset, limit);
        } else if (action_v != nullptr && action_v->is_string() && action == "grep") {
            std::string pattern;
            if (const JsonValue* p = args.find("pattern"); p != nullptr && !p->is_null()) {
                if (!p->is_string()) throw Refused("grep needs a pattern (a regular expression).");
                pattern = p->string_val;
            }
            res.text = grep(root, pattern, path);
        } else {
            throw Refused("Unknown action \"" + action + "\": use about, list, read or grep.");
        }
        res.ok = true;
    } catch (const Refused& why) {
        res.refused = true;
        res.text = why.what();
    } catch (const ReadFailed& why) {
        res.text = std::string("The source could not be read: ") + why.what() + ".";
    } catch (const std::exception& why) {
        res.text = std::string("The source could not be read: ") + why.what() + ".";
    }
    return res;
}

}  // namespace nexus::app::broker
