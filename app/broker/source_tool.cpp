// nexus_source (docs/house.md): the source of the running build, read from the folder it was staged in. v1.0.80:
// drivers/rpc/nexus_rpc/house_tool.py and drivers/claude/src/house.ts, whose words these are. It reads files, so the
// server runs it off its loop, a grep under v1's limit of 2 seconds (kSourceGrepMs). A grep matches in linear time
// (line_regex.h) and stops by itself at a count of steps, for a caller with no clock.
#include "app/broker/house_tools.h"
#include "app/broker/line_regex.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::broker {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t kReadDefault = 400;
constexpr std::size_t kReadMax = 2000;
constexpr std::size_t kOutputMax = 1u << 20;
constexpr std::size_t kGrepMatches = 200;
constexpr std::size_t kGrepLine = 300;
constexpr std::size_t kGrepFileMax = 4u << 20;
constexpr std::size_t kSniff = 8192;
// A few seconds of matching: over this tree (75 MB), some ten states at each character.
constexpr std::uint64_t kStepBudget = std::uint64_t(1) << 30;
constexpr const char* kStart = "docs/the-code-that-runs-you.md";

BrokerInfraResult ok_text(std::string text) {
    BrokerInfraResult r;
    r.ok = true;
    r.text = std::move(text);
    r.action = "source";
    return r;
}
BrokerInfraResult err_text(std::string text) {
    BrokerInfraResult r;
    r.ok = false;
    r.refused = true;
    r.text = std::move(text);
    r.action = "source";
    return r;
}

std::string word_of(const JsonValue& v) {
    if (v.is_string()) return v.string_val;
    if (v.is_int()) return std::to_string(v.int_val);
    if (v.is_bool()) return v.bool_val ? "True" : "False";
    if (v.is_null()) return "None";
    return "";
}

// The line as v1 shows it: valid UTF-8, at most its first 300 characters.
std::string shown_line(const std::string& line) {
    const std::vector<char32_t> cps = utf8_code_points(line);
    return utf8_text(cps, kGrepLine) + (cps.size() > kGrepLine ? "\u2026" : "");
}

std::string budget_text() {
    return "grep stopped after " + std::to_string(kStepBudget) + " steps; narrow the pattern or the path.";
}

std::optional<fs::path> real_of(const fs::path& path) {
    std::error_code ec;
    fs::path c = fs::canonical(path, ec);
    if (ec) return std::nullopt;
    return c;
}

bool is_fifo_path(const fs::path& path) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(path, ec);
    if (!ec && fs::is_fifo(st)) return true;
    const fs::file_status followed = fs::status(path, ec);
    return !ec && fs::is_fifo(followed);
}

std::string read_file(const fs::path& path, std::string& err) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        err = "cannot open";
        return {};
    }
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) err = "cannot read";
    return data;
}

bool binary_head(const std::string& data) {
    const std::size_t n = std::min(data.size(), kSniff);
    const auto at = data.find('\0');
    return at != std::string::npos && at < n;
}

std::vector<std::string> split_lines(const std::string& data) {
    std::vector<std::string> parts;
    std::string piece;
    for (char ch : data) {
        if (ch == '\n') { parts.push_back(piece); piece.clear(); }
        else piece.push_back(ch);
    }
    parts.push_back(piece);
    if (!parts.empty() && parts.back().empty()) parts.pop_back();
    for (auto& line : parts) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
    }
    return parts;
}

bool under_root(const fs::path& root, const fs::path& real, std::string& rel) {
    if (real == root) {
        rel.clear();
        return true;
    }
    const fs::path relative = real.lexically_relative(root);
    if (relative.empty()) return false;
    for (const fs::path& part : relative) {
        if (part == "..") return false;
    }
    rel = relative.generic_string();
    return true;
}

bool resolve(const fs::path& root, const std::string& path, fs::path& real, std::string& rel, std::string& err) {
    if (!path.empty() && (path[0] == '/' || path[0] == '\\')) {
        err = "Refused: \"" + path + "\" is an absolute path; give a path relative to the repository root.";
        return false;
    }
    std::string seg;
    for (std::size_t i = 0; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/' || path[i] == '\\') {
            if (seg == "..") {
                err = "Refused: \"" + path + "\" holds \"..\"; give a path inside the source, relative to the repository root.";
                return false;
            }
            seg.clear();
        } else seg.push_back(path[i]);
    }
    const fs::path joined = path.empty() ? root : root / path;
    auto got = real_of(joined);
    if (!got) {
        err = "\"" + path + "\" is not in the source; list its directory to see what is.";
        return false;
    }
    real = *got;
    if (!under_root(root, real, rel)) {
        err = "Refused: \"" + path + "\" leads outside the source.";
        return false;
    }
    return true;
}

std::string about_text(const fs::path& root, const std::string& build, const std::string& version, std::string& err) {
    const fs::path facts_path = root / "NEXUS-SOURCE";
    std::error_code ec;
    if (!fs::is_regular_file(facts_path, ec)) {
        err = "The source has no NEXUS-SOURCE file, so it cannot say which commit it was built from.";
        return {};
    }
    std::string io;
    std::string data = read_file(facts_path, io);
    if (!io.empty() && data.empty()) {
        err = "The source has no NEXUS-SOURCE file, so it cannot say which commit it was built from.";
        return {};
    }
    std::map<std::string, std::string> told;
    std::string line;
    for (std::size_t i = 0; i <= data.size(); ++i) {
        if (i == data.size() || data[i] == '\n') {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            std::size_t b = 0;
            while (b < line.size() && (line[b] == ' ' || line[b] == '\t')) ++b;
            line = line.substr(b);
            auto sp = line.find(' ');
            std::string key = sp == std::string::npos ? line : line.substr(0, sp);
            std::string value = sp == std::string::npos ? "" : line.substr(sp + 1);
            while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.erase(value.begin());
            if ((key == "commit" || key == "changes" || key == "version" || key == "files") && !told.count(key))
                told[key] = value;
            line.clear();
        } else line.push_back(data[i]);
    }
    auto pick = [&](const char* k) {
        auto it = told.find(k);
        return it == told.end() || it->second.empty() ? std::string("unknown") : it->second;
    };
    const std::string ver = !version.empty() ? version : pick("version");
    return "build: " + (build.empty() ? "unknown" : build) + "\nversion: " + ver + "\ncommit: " + pick("commit") +
           "\nchanges: " + pick("changes") + "\nfiles: " + pick("files") + "\nStart at " + kStart;
}

bool byte_less(const std::string& a, const std::string& b) {
    const std::size_t n = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]), cb = static_cast<unsigned char>(b[i]);
        if (ca != cb) return ca < cb;
    }
    return a.size() < b.size();
}

void list_names(const fs::path& real, std::vector<std::string>& names) {
    std::error_code ec;
    for (fs::directory_iterator it(real, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (ec) break;
        names.push_back(it->path().filename().string());
    }
    std::sort(names.begin(), names.end(), byte_less);
}

bool is_dir_nofollow(const fs::path& path) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(path, ec);
    return !ec && fs::is_directory(st);
}

std::string do_list(const fs::path& real, const std::string& rel, std::string& err) {
    if (is_fifo_path(real)) {
        err = "\"" + rel + "\" is a fifo; it is not read.";
        return {};
    }
    if (!is_dir_nofollow(real)) {
        err = "\"" + rel + "\" is a file; read it with action read.";
        return {};
    }
    std::vector<std::string> names;
    list_names(real, names);
    if (names.empty()) return "(empty directory)";
    std::string out;
    std::size_t size = 0;
    for (const auto& name : names) {
        const bool dir = is_dir_nofollow(real / name);
        const std::string shown = name + (dir ? "/" : "");
        size += shown.size() + 1;
        if (size > kOutputMax) {
            if (!out.empty()) out.push_back('\n');
            out += "(cut at 1 MiB; list a directory below this one)";
            break;
        }
        if (!out.empty()) out.push_back('\n');
        out += shown;
    }
    return out;
}

std::string do_read(const fs::path& real, const std::string& rel, const std::string& path, int offset, int limit,
                    std::string& err) {
    if (path.empty()) {
        err = "read needs a path to a file, relative to the repository root.";
        return {};
    }
    if (limit > static_cast<int>(kReadMax)) {
        err = "limit is at most 2000 lines.";
        return {};
    }
    if (is_fifo_path(real)) {
        err = "\"" + rel + "\" is a fifo; it is not read.";
        return {};
    }
    if (is_dir_nofollow(real)) {
        err = "\"" + rel + "\" is a directory; list it with action list.";
        return {};
    }
    std::error_code ec;
    if (!fs::is_regular_file(real, ec)) {
        err = "\"" + rel + "\" is not a regular file.";
        return {};
    }
    std::string io;
    std::string data = read_file(real, io);
    if (!io.empty()) {
        err = "The source could not be read: " + io + ".";
        return {};
    }
    if (binary_head(data)) {
        err = "\"" + rel + "\" is binary; only text files are read.";
        return {};
    }
    auto lines = split_lines(data);
    if (lines.empty()) return "(empty file)";
    if (offset > static_cast<int>(lines.size())) {
        err = "\"" + rel + "\" has " + std::to_string(lines.size()) + " lines; offset " + std::to_string(offset) +
              " is past its end.";
        return {};
    }
    std::string out;
    std::size_t size = 0;
    int last = offset - 1;
    const int end = std::min(offset + limit - 1, static_cast<int>(lines.size()));
    for (int n = offset; n <= end; ++n) {
        char rowbuf[32];
        std::snprintf(rowbuf, sizeof rowbuf, "%6d\t", n);
        std::string row = rowbuf + utf8_text(utf8_code_points(lines[static_cast<std::size_t>(n - 1)]), std::string::npos);
        size += row.size() + 1;
        if (size > kOutputMax - 100) break;
        if (!out.empty()) out.push_back('\n');
        out += row;
        last = n;
    }
    if (out.empty()) {
        err = "Line " + std::to_string(offset) + " of \"" + rel + "\" is longer than 1 MiB; grep for what you need in it.";
        return {};
    }
    if (last < static_cast<int>(lines.size())) {
        out += "\n(lines " + std::to_string(offset) + "-" + std::to_string(last) + " of " + std::to_string(lines.size()) +
               "; read on with offset " + std::to_string(last + 1) + ")";
    }
    return out;
}

void walk_files(const fs::path& real, const std::string& rel, std::vector<std::pair<std::string, std::string>>& out) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(real, ec);
    if (ec || fs::is_symlink(st) || fs::is_fifo(st)) return;
    if (fs::is_directory(st)) {
        std::vector<std::string> names;
        list_names(real, names);
        for (const auto& name : names) {
            const fs::path child = real / name;
            const fs::file_status cst = fs::symlink_status(child, ec);
            if (ec) { ec.clear(); continue; }
            if (fs::is_symlink(cst) || fs::is_fifo(cst)) continue;
            const std::string child_rel = rel.empty() ? name : rel + "/" + name;
            if (fs::is_directory(cst)) walk_files(child, child_rel, out);
            else if (fs::is_regular_file(cst)) out.emplace_back(child.string(), child_rel);
        }
        return;
    }
    if (fs::is_regular_file(st)) out.emplace_back(real.string(), rel);
}

std::string do_grep(const LineRegex& regex, const fs::path& real, const std::string& rel,
                    const std::atomic<bool>& stop, std::string& err) {
    if (is_fifo_path(real)) {
        err = "\"" + rel + "\" is a fifo; it is not read.";
        return {};
    }
    std::vector<std::pair<std::string, std::string>> files;
    walk_files(real, rel, files);
    std::vector<std::string> out;
    int skipped = 0;
    bool more = false;
    std::uint64_t steps = 0;
    for (const auto& file : files) {
        if (stop.load(std::memory_order_acquire)) {
            err = "The grep was stopped.";
            return {};
        }
        std::error_code ec;
        const fs::path fp(file.first);
        if (is_fifo_path(fp) || !fs::is_regular_file(fp, ec)) { ++skipped; continue; }
        const auto sz = fs::file_size(fp, ec);
        if (ec || sz > kGrepFileMax) { ++skipped; continue; }
        std::string io;
        std::string data = read_file(fp, io);
        if (!io.empty()) { ++skipped; continue; }
        if (binary_head(data)) { ++skipped; continue; }
        const std::string& required = regex.required();
        if (data.find(required) == std::string::npos) continue;
        const auto lines = split_lines(data);
        for (std::size_t n = 0; n < lines.size(); ++n) {
            if (lines[n].find(required) == std::string::npos) continue;
            const LineRegex::Hit h = regex.search(lines[n], steps, kStepBudget, stop);
            if (h == LineRegex::Hit::Stopped) {
                err = "The grep was stopped.";
                return {};
            }
            if (h == LineRegex::Hit::Budget) {
                err = budget_text();
                return {};
            }
            if (h == LineRegex::Hit::Yes) {
                if (out.size() == kGrepMatches) { more = true; break; }
                out.push_back(file.second + ":" + std::to_string(n + 1) + ": " + shown_line(lines[n]));
            }
        }
        if (more) {
            out.push_back("(stopped at 200 matches; narrow the pattern or the path)");
            break;
        }
    }
    if (out.empty()) out.push_back("No matches.");
    if (skipped) {
        out.push_back(std::string("(") + std::to_string(skipped) + (skipped == 1 ? " file" : " files") +
                      " skipped: over 4 MiB, or binary)");
    }
    std::string text;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (i) text.push_back('\n');
        text += out[i];
    }
    return text;
}

bool whole_number(const JsonValue* v, int& out) {
    if (v == nullptr) return false;
    if (!v->is_int() || v->int_val < 1 || v->int_val > 1000000000) return false;
    out = static_cast<int>(v->int_val);
    return true;
}

}  // namespace

BrokerInfraResult source_call(const SourceBinding& source, const JsonValue& args, const std::atomic<bool>& stop) {
    if (source.dir.empty()) return err_text("This server has no source folder for the build that is running you.");
    if (!args.is_object()) return err_text("Supply an action: about, list, read or grep.");
    auto root = real_of(fs::path(source.dir));
    if (!root)
        return err_text("The source folder of the build serving you is gone; the server may have moved on to another build.");
    const JsonValue* action_v = args.find("action");
    const std::string action = action_v == nullptr ? "" : word_of(*action_v);
    std::string path;
    if (const JsonValue* pth = args.find("path")) {
        if (pth->is_string()) path = pth->string_val;
        else if (pth->is_null() || (pth->is_int() && pth->int_val == 0)) path.clear();
        else return err_text("path is text, relative to the repository root.");
    }
    std::string err;
    if (action == "about") {
        std::string text = about_text(*root, source.build, source.version, err);
        return err.empty() ? ok_text(std::move(text)) : err_text(err);
    }
    if (action == "list" || action == "read" || action == "grep") {
        if (action == "grep") {
            const JsonValue* pat = args.find("pattern");
            std::string pattern;
            if (pat == nullptr || pat->is_null()) pattern.clear();
            else if (!pat->is_string()) return err_text("grep needs a pattern (a regular expression).");
            else pattern = pat->string_val;
            if (pattern.empty()) return err_text("grep needs a pattern (a regular expression).");
            LineRegex regex;
            if (std::string why; !regex.compile(pattern, why))
                return err_text("The pattern is not a regular expression: " + why);
            fs::path real;
            std::string rel;
            if (!resolve(*root, path, real, rel, err)) return err_text(err);
            std::string text = do_grep(regex, real, rel, stop, err);
            return err.empty() ? ok_text(std::move(text)) : err_text(err);
        }
        fs::path real;
        std::string rel;
        if (!resolve(*root, path, real, rel, err)) return err_text(err);
        if (action == "list") {
            std::string text = do_list(real, rel, err);
            return err.empty() ? ok_text(std::move(text)) : err_text(err);
        }
        int offset = 1, limit = static_cast<int>(kReadDefault);
        if (const JsonValue* o = args.find("offset")) {
            if (!whole_number(o, offset)) return err_text("offset and limit are whole numbers from 1.");
        }
        if (const JsonValue* l = args.find("limit")) {
            if (!whole_number(l, limit)) return err_text("offset and limit are whole numbers from 1.");
        }
        std::string text = do_read(real, rel, path, offset, limit, err);
        return err.empty() ? ok_text(std::move(text)) : err_text(err);
    }
    return err_text("Unknown action \"" + action + "\": use about, list, read or grep.");
}

}  // namespace nexus::app::broker
