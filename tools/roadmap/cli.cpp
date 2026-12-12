#include "cli.hpp"

#include <algorithm>
#include "quote.hpp"
#include "roadmap.hpp"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

#include "cli_text.inc"

namespace {

constexpr int kExitOk = 0;
constexpr int kExitDrift = 1;
constexpr int kExitRefused = 2;
constexpr std::size_t kPathLimit = 1024 * 1024;

std::string version_string() {
#ifdef NEXUS_ROADMAP_VERSION
    return NEXUS_ROADMAP_VERSION;
#else
    return "dev";
#endif
}

std::string example_indented() {
    std::string e = k_example_data;
    while (!e.empty() && e.back() == '\n') e.pop_back();
    std::string out = "  ";
    for (char c : e) {
        out.push_back(c);
        if (c == '\n') out += "  ";
    }
    return out;
}

std::string form_topic() {
    return std::string(k_form_0) + example_indented() + k_form_1 + k_form_2 + k_form_3;
}

const std::map<std::string, std::string> kVerbHelp = {
    {"example", k_help_example},
    {"render", k_help_render},
    {"check", k_help_check},
};

struct App {
    std::string dir;
    std::string* out = nullptr;
    std::string* err = nullptr;

    int refuse(const std::string& msg) const {
        *err += "nova-roadmap: REFUSED: " + msg + "\nrun: nova-roadmap help\n";
        return kExitRefused;
    }
};

bool is_abs_path(const std::string& p) { return fs::path(p).is_absolute(); }

std::string clean_path(const std::string& path) {
    if (path.empty()) return ".";
    const bool rooted = path[0] == '/';
    std::string out;
    int dotdot = 0;
    std::size_t r = 0;
    if (rooted) {
        out = "/";
        r = 1;
        dotdot = 1;
    }
    const std::size_t n = path.size();
    while (r < n) {
        if (path[r] == '/') {
            ++r;
            continue;
        }
        if (path[r] == '.' && (r + 1 == n || path[r + 1] == '/')) {
            ++r;
            continue;
        }
        if (path[r] == '.' && r + 1 < n && path[r + 1] == '.' && (r + 2 == n || path[r + 2] == '/')) {
            r += 2;
            if (static_cast<int>(out.size()) > dotdot) {
                if (!out.empty()) out.pop_back();
                while (static_cast<int>(out.size()) > dotdot && out.back() != '/') out.pop_back();
            } else if (!rooted) {
                if (!out.empty()) out.push_back('/');
                out += "..";
                dotdot = static_cast<int>(out.size());
            }
            continue;
        }
        if ((rooted && out.size() != 1) || (!rooted && !out.empty())) out.push_back('/');
        while (r < n && path[r] != '/') out.push_back(path[r++]);
    }
    if (out.empty()) return ".";
    return out;
}

std::string path_join(const std::string& a, const std::string& b) {
    if (a.empty()) return clean_path(b);
    if (b.empty()) return clean_path(a);
    return clean_path(a + "/" + b);
}

std::string path_dir(std::string p) {
    p = clean_path(p);
    if (p == "/") return "/";
    const auto s = p.rfind('/');
    if (s == std::string::npos) return ".";
    if (s == 0) return "/";
    return p.substr(0, s);
}

std::string abs_path(const std::string& p) {
    if (is_abs_path(p)) return clean_path(p);
    std::error_code ec;
    const auto cwd = fs::current_path(ec);
    if (ec) return p;
    return clean_path(path_join(cwd.generic_string(), p));
}

bool rel_path(const std::string& base_in, const std::string& targ_in, std::string& rel, std::string& err) {
    const std::string base = clean_path(base_in);
    const std::string targ = clean_path(targ_in);
    if (base == targ) {
        rel = ".";
        return true;
    }
    const bool bs = !base.empty() && base[0] == '/';
    const bool ts = !targ.empty() && targ[0] == '/';
    if (bs != ts) {
        err = "Rel: can't make " + targ_in + " relative to " + base_in;
        return false;
    }
    std::size_t b0 = 0, bi = 0, t0 = 0, ti = 0;
    const std::size_t bl = base.size(), tl = targ.size();
    for (;;) {
        while (bi < bl && base[bi] != '/') ++bi;
        while (ti < tl && targ[ti] != '/') ++ti;
        if (base.compare(b0, bi - b0, targ, t0, ti - t0) != 0) break;
        if (bi < bl) ++bi;
        if (ti < tl) ++ti;
        b0 = bi;
        t0 = ti;
        if (b0 == bl && t0 == tl) break;
    }
    if (b0 < bl && base.compare(b0, bi - b0, "..") == 0) {
        err = "Rel: can't make " + targ_in + " relative to " + base_in;
        return false;
    }
    if (b0 != bl) {
        int seps = 0;
        for (std::size_t i = b0; i < bl; ++i)
            if (base[i] == '/') ++seps;
        std::string buf = "..";
        for (int i = 0; i < seps; ++i) buf += "/..";
        if (t0 != tl) {
            buf.push_back('/');
            buf += targ.substr(t0);
        }
        rel = clean_path(buf);
        return true;
    }
    rel = targ.substr(t0);
    return true;
}

std::string app_path(const App& a, const std::string& p) {
    if (a.dir.empty() || is_abs_path(p)) return p;
    return path_join(a.dir, p);
}

bool is_local(const std::string& path) {
    if (path.empty() || is_abs_path(path)) return false;
    bool has_dots = false;
    std::size_t i = 0;
    while (i <= path.size()) {
        const auto slash = path.find('/', i);
        const auto part = path.substr(i, slash == std::string::npos ? std::string::npos : slash - i);
        if (part == "." || part == "..") {
            has_dots = true;
            break;
        }
        if (slash == std::string::npos) break;
        i = slash + 1;
    }
    const std::string c = has_dots ? clean_path(path) : path;
    if (c == ".." || c.rfind("../", 0) == 0) return false;
    return true;
}

std::string in_project(const std::string& name) {
    auto bad = [&]() {
        return name + ": name a file by its path relative to your project, outside any .git";
    };
    if (name.empty() || is_abs_path(name) || !is_local(name)) return bad();
    std::string cur;
    auto check = [&](const std::string& part) {
        return part == ".git";
    };
    for (char c : name) {
        if (c == '/') {
            if (check(cur)) return bad();
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (check(cur)) return bad();
    return "";
}

bool within_root(const fs::path& root, const fs::path& cand) {
    std::string r = root.generic_string();
    std::string c = cand.generic_string();
    if (!r.empty() && r.back() == '/') r.pop_back();
    if (!c.empty() && c.back() == '/') c.pop_back();
    if (c == r) return true;
    return c.size() > r.size() && c.compare(0, r.size(), r) == 0 && c[r.size()] == '/';
}

struct ReadIn {
    std::string text;
    std::string error;
    bool missing = false;
};

// Resolve symlinks on `full` (including dangling symlinks whose target does not exist yet)
// while verifying that every hop stays strictly inside `root`.
bool resolve_in_project(const fs::path& root, const fs::path& full, fs::path& out) {
    fs::path cur = full;
    std::error_code ec;
    for (int hop = 0; hop < 32; ++hop) {
        const fs::path parent = fs::weakly_canonical(cur.parent_path(), ec);
        if (ec || !within_root(root, parent)) return false;
        const fs::path candidate = parent / cur.filename();
        if (!within_root(root, candidate)) return false;
        const fs::file_status lst = fs::symlink_status(candidate, ec);
        if (ec || lst.type() != fs::file_type::symlink) {
            out = candidate;
            return true;
        }
        const fs::path link_target = fs::read_symlink(candidate, ec);
        if (ec) return false;
        cur = link_target.is_absolute() ? link_target : (parent / link_target);
        cur = cur.lexically_normal();
    }
    return false;
}

ReadIn read_in(const fs::path& root, const std::string& name) {
    if (auto e = in_project(name); !e.empty()) return {{}, e, false};
    const fs::path full = root / fs::path(name);
    std::error_code ec;
    const fs::file_status lst = fs::symlink_status(full, ec);
    if (ec || lst.type() == fs::file_type::not_found) {
        return {{}, name + " is not in your project: file does not exist", true};
    }
    fs::path canon;
    if (!resolve_in_project(root, full, canon)) {
        return {{}, name + ": cannot read it in your project (path escapes from parent)", false};
    }
    const fs::file_status cst = fs::status(canon, ec);
    if (ec || cst.type() == fs::file_type::not_found) {
        return {{}, name + " is not in your project: file does not exist", true};
    }
    if (cst.type() != fs::file_type::regular) return {{}, name + " is not a file", false};
    const auto sz = fs::file_size(canon, ec);
    if (ec) return {{}, name + ": " + ec.message(), false};
    if (sz > kPathLimit) return {{}, name + " exceeds 1 MiB", false};
    std::ifstream in(canon, std::ios::binary);
    if (!in) return {{}, name + ": cannot read it in your project (open)", false};
    std::string text(static_cast<std::size_t>(sz), '\0');
    if (sz > 0) in.read(text.data(), static_cast<std::streamsize>(sz));
    if (!in) return {{}, name + ": cannot read it in your project (read)", false};
    return {std::move(text), "", false};
}

std::string write_in(const fs::path& root, const std::string& name, const std::string& text) {
    const fs::path full = root / fs::path(name);
    fs::path target;
    if (!resolve_in_project(root, full, target)) {
        return name + ": cannot write it in your project (path escapes from parent)";
    }
    const int fd = ::open(target.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return name + ": cannot write it in your project (" + std::strerror(errno) + ")";
    std::size_t off = 0;
    while (off < text.size()) {
        const ssize_t n = ::write(fd, text.data() + off, text.size() - off);
        if (n < 0) {
            const int e = errno;
            ::close(fd);
            return name + ": " + std::strerror(e);
        }
        off += static_cast<std::size_t>(n);
    }
    if (::close(fd) != 0) return name + ": " + std::strerror(errno);
    return "";
}

struct Request {
    std::string action;
    std::string topic;
    std::string data;
    std::optional<std::string> page;
    std::string source;
    std::map<std::string, std::string> evidence;
    std::string data_path;
    std::string page_path;
    std::string project;
};

std::pair<std::string, std::string> request_result(Request r);

std::pair<std::string, std::string> request_result(Request r);

std::pair<std::string, std::string> from_paths(Request r) {
    if (r.project.empty() || !is_abs_path(r.project)) {
        return {"", "dataPath and pagePath need your project, and this session has none: give data and page as contents"};
    }
    if ((!r.data_path.empty() && !r.data.empty()) || (!r.page_path.empty() && r.page.has_value())) {
        return {"", "give each document once: data or dataPath, page or pagePath"};
    }
    std::error_code ec;
    if (!fs::is_directory(r.project, ec)) {
        return {"", "cannot open your project " + r.project + ": " + (ec ? ec.message() : "not a directory")};
    }
    const fs::path root = fs::weakly_canonical(fs::path(r.project), ec);
    if (ec) return {"", "cannot open your project " + r.project + ": " + ec.message()};
    if (!r.data_path.empty()) {
        ReadIn got = read_in(root, r.data_path);
        if (!got.error.empty()) return {"", got.error};
        r.data = std::move(got.text);
    }
    const std::string page_name = r.page_path;
    const std::string action = r.action;
    if (!page_name.empty()) {
        ReadIn got = read_in(root, page_name);
        if (got.error.empty()) r.page = std::move(got.text);
        else if (got.missing) r.page.reset();
        else return {"", got.error};
    }
    r.data_path.clear();
    r.page_path.clear();
    auto got = request_result(r);
    if (!got.second.empty() || page_name.empty() || action != "render") return got;
    if (auto err = write_in(root, page_name, got.first); !err.empty()) return {"", err};
    return {"OK: wrote " + page_name + " (" + std::to_string(got.first.size()) + " bytes)\n", ""};
}


std::string join_changed(const std::vector<std::string>& v) {
    std::string s;
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (i) s += ", ";
        s += v[i];
    }
    return s;
}

std::pair<std::string, std::string> request_result(Request r) {
    if (r.action == "help" || r.action == "version") {
        std::vector<std::string> args{r.action};
        if (!r.topic.empty()) {
            if (r.action != "help") return {"", "topic is only valid with help"};
            args.push_back(r.topic);
        }
        std::string out, err;
        if (roadmap_run("", args, out, err) != kExitOk) {
            while (!err.empty() && (err.back() == '\n' || err.back() == '\r')) err.pop_back();
            return {"", err};
        }
        return {out, ""};
    }
    if (r.action == "example") return {std::string(k_example_data), ""};
    if (r.action != "render" && r.action != "check") return {"", "unknown roadmap action"};
    if (!r.data_path.empty() || !r.page_path.empty()) return from_paths(std::move(r));
    if (r.source.empty()) r.source = "docs/roadmap.sexp";
    RoadmapOut dec = roadmap_decode(r.source, r.data);
    if (!dec.error.empty()) return {"", dec.error};
    std::vector<std::string> names;
    for (const auto& kv : r.evidence) names.push_back(kv.first);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) {
        auto got = dec.roadmap->apply_evidence(name, r.evidence[name]);
        if (!got.second.empty()) return {"", got.second};
    }
    if (!r.page.has_value()) {
        if (r.action == "check") return {"", "DRIFT: the roadmap page is missing"};
        return dec.roadmap->starter(r.source);
    }
    auto spliced = dec.roadmap->splice(*r.page, r.source);
    if (!spliced.second.empty() || r.action == "render") return spliced;
    if (spliced.first != *r.page) return {"", "DRIFT: " + join_changed(dec.roadmap->changed(*r.page, spliced.first))};
    return {"Up to date", ""};
}

}  // namespace

std::string roadmap_version() { return version_string(); }

std::string roadmap_example_data() { return k_example_data; }

namespace {

struct Flags {
    std::map<std::string, std::string> str;
    std::map<std::string, bool> given;
    std::map<std::string, bool> boolean;
    std::string error;
    bool help = false;
};

bool parse_bool(const std::string& s, bool& v) {
    if (s == "1" || s == "t" || s == "T" || s == "true" || s == "TRUE" || s == "True") {
        v = true;
        return true;
    }
    if (s == "0" || s == "f" || s == "F" || s == "false" || s == "FALSE" || s == "False") {
        v = false;
        return true;
    }
    return false;
}


struct Parsed {
    Flags flags;
    std::vector<std::string> rest;
};

Parsed parse_args(const std::vector<std::string>& spec_str, const std::vector<std::string>& spec_bool,
                  const std::vector<std::string>& args) {
    Parsed p;
    std::vector<std::string> rest;
    bool end = false;
    p.flags = Flags{};
    for (const auto& n : spec_str) p.flags.str[n] = "";
    for (const auto& n : spec_bool) p.flags.boolean[n] = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& s = args[i];
        if (end || s.size() < 2 || s[0] != '-') {
            end = true;
            rest.push_back(s);
            continue;
        }
        int minuses = 1;
        if (s[1] == '-') {
            ++minuses;
            if (s.size() == 2) {
                end = true;
                continue;
            }
        }
        std::string name = s.substr(static_cast<std::size_t>(minuses));
        if (name.empty() || name[0] == '-' || name[0] == '=') {
            p.flags.error = "bad flag syntax: " + s;
            return p;
        }
        bool has_value = false;
        std::string value;
        const auto eq = name.find('=');
        if (eq != std::string::npos) {
            value = name.substr(eq + 1);
            name = name.substr(0, eq);
            has_value = true;
        }
        const bool is_bool = p.flags.boolean.count(name) != 0;
        const bool is_str = p.flags.str.count(name) != 0;
        if (!is_bool && !is_str) {
            if (name == "help" || name == "h") {
                p.flags.help = true;
                return p;
            }
            p.flags.error = "flag provided but not defined: -" + name;
            return p;
        }
        if (is_bool) {
            if (has_value) {
                bool v = false;
                if (!parse_bool(value, v)) {
                    p.flags.error = "invalid boolean value " + go_quote(value) + " for -" + name +
                                    ": strconv.ParseBool: parsing " + go_quote(value) + ": invalid syntax";
                    return p;
                }
                p.flags.boolean[name] = v;
            } else {
                p.flags.boolean[name] = true;
            }
        } else {
            if (!has_value) {
                if (i + 1 >= args.size()) {
                    p.flags.error = "flag needs an argument: -" + name;
                    return p;
                }
                value = args[++i];
            }
            p.flags.str[name] = value;
            p.flags.given[name] = true;
        }
    }
    p.rest = std::move(rest);
    return p;
}

int with_flags(const App& a, const std::string& verb, const std::vector<std::string>& spec_str,
               const std::vector<std::string>& spec_bool, const std::vector<std::string>& args, Parsed& out) {
    out = parse_args(spec_str, spec_bool, args);
    if (out.flags.help) {
        auto it = kVerbHelp.find(verb);
        if (it != kVerbHelp.end()) *a.out += it->second;
        return kExitOk;
    }
    if (!out.flags.error.empty()) return a.refuse(verb + ": " + out.flags.error);
    if (!out.rest.empty()) return a.refuse(verb + " takes no arguments, only flags; got " + go_quote_list(out.rest));
    return -1;
}

std::string read_file_err(const std::string& path, std::string& data) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return "open " + path + ": no such file or directory";
    in.seekg(0, std::ios::end);
    const auto n = in.tellg();
    if (n < 0) return "open " + path + ": cannot read";
    in.seekg(0);
    data.assign(static_cast<std::size_t>(n), '\0');
    if (n > 0) in.read(data.data(), n);
    if (!in) return "open " + path + ": cannot read";
    return "";
}

int help_cmd(const App& a, const std::vector<std::string>& args) {
    if (args.empty()) {
        *a.out += k_banner;
        return kExitOk;
    }
    if (args.size() > 1) return a.refuse("help takes one topic: a verb, or form");
    if (args[0] == "form") {
        *a.out += form_topic();
        return kExitOk;
    }
    auto it = kVerbHelp.find(args[0]);
    if (it == kVerbHelp.end()) {
        return a.refuse("help " + args[0] + ": no such topic; the topics are example, render, check and form");
    }
    *a.out += it->second;
    return kExitOk;
}

int example_cmd(const App& a, const std::vector<std::string>& args) {
    Parsed p;
    if (const int code = with_flags(a, "example", {"out"}, {"dry-run"}, args, p); code >= 0) return code;
    const bool out_given = p.flags.given["out"];
    if (out_given && p.flags.str["out"].empty()) return a.refuse("example: --out cannot be empty");
    const std::string flag_out = out_given ? p.flags.str["out"] : "docs/roadmap.sexp";
    const std::string path = app_path(a, flag_out);
    std::error_code ec;
    const auto st = fs::symlink_status(path, ec);
    if (!ec && st.type() != fs::file_type::not_found) {
        return a.refuse(flag_out + " is there already; example never writes over data");
    }
    if (ec && ec != std::errc::no_such_file_or_directory) {
        return a.refuse(flag_out + " is there already; example never writes over data");
    }
    const std::string body = k_example_data;
    if (p.flags.boolean["dry-run"]) {
        *a.out += "DRY RUN: would write " + flag_out + " (" + std::to_string(body.size()) + " bytes)\n";
        return kExitOk;
    }
    const fs::path parent = fs::path(path).parent_path();
    if (!parent.empty()) {
        fs::create_directories(parent, ec);
        if (ec) return a.refuse(ec.message());
    }
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return a.refuse(std::strerror(errno));
    std::size_t off = 0;
    while (off < body.size()) {
        const ssize_t n = ::write(fd, body.data() + off, body.size() - off);
        if (n < 0) {
            const int e = errno;
            ::close(fd);
            return a.refuse(std::strerror(e));
        }
        off += static_cast<std::size_t>(n);
    }
    if (::close(fd) != 0) return a.refuse(std::strerror(errno));
    *a.out += "OK: wrote " + flag_out + "\nnext: nova-roadmap render --file " + flag_out + "\n";
    return kExitOk;
}

int render_cmd(const App& a, const std::vector<std::string>& args, bool check) {
    const std::string verb = check ? "check" : "render";
    std::vector<std::string> bools;
    if (!check) bools.push_back("dry-run");
    Parsed p;
    if (const int code = with_flags(a, verb, {"file", "out", "evidence"}, bools, args, p); code >= 0) return code;
    const bool file_given = p.flags.given["file"];
    const bool out_given = p.flags.given["out"];
    if (file_given && p.flags.str["file"].empty()) return a.refuse(verb + ": --file cannot be empty");
    if (out_given && p.flags.str["out"].empty()) return a.refuse(verb + ": --out cannot be empty");
    const std::string file_flag = file_given ? p.flags.str["file"] : "docs/roadmap.sexp";
    const std::string out_flag = out_given ? p.flags.str["out"] : "ROADMAP.md";
    const std::string evidence_flag = p.flags.str["evidence"];
    std::string ev = evidence_flag;
    if (!ev.empty()) ev = app_path(a, ev);
    LoadOut loaded = roadmap_load(app_path(a, file_flag), ev);
    if (!loaded.error.empty()) return a.refuse(loaded.error);
    std::string rel, rel_err;
    const std::string file_abs = abs_path(app_path(a, file_flag));
    const std::string out_abs = abs_path(app_path(a, out_flag));
    if (!rel_path(path_dir(out_abs), file_abs, rel, rel_err)) return a.refuse(rel_err);
    const std::string stats = std::to_string(loaded.roadmap->areas.size()) + " areas, " +
                              std::to_string(loaded.roadmap->rows()) + " rows; " + std::to_string(loaded.files) +
                              " evidence files, " + std::to_string(loaded.entries) + " entries";
    const std::string out_path = app_path(a, out_flag);
    std::string have;
    std::error_code ec;
    const auto st = fs::symlink_status(out_path, ec);
    const bool missing = ec || st.type() == fs::file_type::not_found;
    if (!missing) {
        if (auto err = read_file_err(out_path, have); !err.empty()) return a.refuse("reading " + out_flag + ": " + err);
    } else if (ec && ec != std::errc::no_such_file_or_directory) {
        return a.refuse("reading " + out_flag + ": open " + out_path + ": " + ec.message());
    }
    if (check) {
        if (missing) {
            *a.err += "DRIFT: " + out_flag + " is missing; run: nova-roadmap render, then commit " + out_flag + "\n";
            return kExitDrift;
        }
        auto page = loaded.roadmap->splice(have, rel);
        if (!page.second.empty()) return a.refuse(out_flag + ": " + page.second);
        if (page.first != have) {
            *a.err += "DRIFT: a table in " + out_flag + " differs from what " + file_flag + " renders (areas: " +
                      join_changed(loaded.roadmap->changed(have, page.first)) + "); run: nova-roadmap render, then commit " +
                      out_flag + "\n";
            return kExitDrift;
        }
        *a.out += "OK: the tables in " + out_flag + " are up to date with " + file_flag + " (" + stats + ")\n";
        return kExitOk;
    }
    std::string page, did;
    if (missing) {
        auto got = loaded.roadmap->starter(rel);
        if (!got.second.empty()) return a.refuse(out_flag + ": " + got.second);
        page = std::move(got.first);
        did = "wrote a starter " + out_flag + "; everything outside the nova-work markers is yours to edit";
    } else {
        auto got = loaded.roadmap->splice(have, rel);
        if (!got.second.empty()) return a.refuse(out_flag + ": " + got.second);
        page = std::move(got.first);
        did = "spliced the tables into " + out_flag;
    }
    if (p.flags.boolean["dry-run"]) {
        *a.out += "DRY RUN: would have " + did + " (" + stats + "); wrote nothing\n";
        return kExitOk;
    }
    if (!missing && page == have) {
        *a.out += "OK: " + out_flag + " is up to date (" + stats + ")\n";
        return kExitOk;
    }
    const int fd = ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return a.refuse("writing " + out_flag + ": " + std::strerror(errno));
    std::size_t off = 0;
    while (off < page.size()) {
        const ssize_t n = ::write(fd, page.data() + off, page.size() - off);
        if (n < 0) {
            const int e = errno;
            ::close(fd);
            return a.refuse("writing " + out_flag + ": " + std::strerror(e));
        }
        off += static_cast<std::size_t>(n);
    }
    if (::close(fd) != 0) return a.refuse("writing " + out_flag + ": " + std::strerror(errno));
    *a.out += "OK: " + did + " (" + stats + ")\n";
    return kExitOk;
}

int run_impl(const std::string& dir, const std::vector<std::string>& args, std::string& out, std::string& err) {
    App a{dir, &out, &err};
    if (args.empty()) {
        out += k_banner;
        return kExitOk;
    }
    const std::string& verb = args[0];
    std::vector<std::string> rest(args.begin() + 1, args.end());
    if (verb == "help" || verb == "-h" || verb == "-help" || verb == "--help") return help_cmd(a, rest);
    if (verb == "version" || verb == "--version") {
        out += "nova-roadmap " + version_string() + "\n";
        return kExitOk;
    }
    if (verb == "example") return example_cmd(a, rest);
    if (verb == "render") return render_cmd(a, rest, false);
    if (verb == "check") return render_cmd(a, rest, true);
    return a.refuse(go_quote(verb) + " is no verb; the verbs are example, render, check, version and help");
}

}  // namespace

int roadmap_run(const std::string& dir, const std::vector<std::string>& args, std::string& out, std::string& err) {
    return run_impl(dir, args, out, err);
}

namespace {

bool eq_fold(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        unsigned char x = static_cast<unsigned char>(a[i]);
        unsigned char y = static_cast<unsigned char>(b[i]);
        if (x >= 'A' && x <= 'Z') x = static_cast<unsigned char>(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = static_cast<unsigned char>(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}

struct Json {
    const std::string& s;
    std::size_t i = 0;
    std::string error;

    explicit Json(const std::string& in) : s(in) {}

    void skip() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
    }
    bool fail(const std::string& m) {
        if (error.empty()) error = m;
        return false;
    }
    int hex(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }
    void append_cp(std::string& o, unsigned int cp) {
        if (cp < 0x80) o.push_back(static_cast<char>(cp));
        else if (cp < 0x800) {
            o.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            o.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            o.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            o.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            o.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            o.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            o.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            o.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            o.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    bool parse_string(std::string& o) {
        if (i >= s.size() || s[i] != '"') return fail("json: expected string");
        ++i;
        o.clear();
        while (i < s.size()) {
            unsigned char c = static_cast<unsigned char>(s[i]);
            if (c == '"') {
                ++i;
                return true;
            }
            if (c == '\\') {
                ++i;
                if (i >= s.size()) return fail("json: unterminated string");
                char e = s[i++];
                switch (e) {
                case '"': case '\\': case '/': o.push_back(e); break;
                case 'b': o.push_back('\b'); break;
                case 'f': o.push_back('\f'); break;
                case 'n': o.push_back('\n'); break;
                case 'r': o.push_back('\r'); break;
                case 't': o.push_back('\t'); break;
                case 'u': {
                    if (i + 4 > s.size()) return fail("json: bad unicode escape");
                    unsigned int cp = 0;
                    for (int k = 0; k < 4; ++k) {
                        int h = hex(s[i++]);
                        if (h < 0) return fail("json: bad unicode escape");
                        cp = (cp << 4) | static_cast<unsigned int>(h);
                    }
                    if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                        i += 2;
                        unsigned int lo = 0;
                        for (int k = 0; k < 4; ++k) {
                            int h = hex(s[i++]);
                            if (h < 0) return fail("json: bad unicode escape");
                            lo = (lo << 4) | static_cast<unsigned int>(h);
                        }
                        if (lo >= 0xDC00 && lo <= 0xDFFF) cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                        else return fail("json: bad unicode escape");
                    }
                    append_cp(o, cp);
                    break;
                }
                default: return fail("json: bad escape");
                }
                continue;
            }
            if (c < 0x20) return fail("json: invalid character in string");
            o.push_back(static_cast<char>(c));
            ++i;
        }
        return fail("json: unterminated string");
    }
    bool parse_literal(const char* lit) {
        const std::size_t n = std::char_traits<char>::length(lit);
        if (s.compare(i, n, lit) != 0) return fail(std::string("json: expected ") + lit);
        i += n;
        return true;
    }
    enum class Kind { String, Null, Object, Other };
    bool skip_value() {
        skip();
        if (i >= s.size()) return fail("unexpected end of JSON input");
        if (s[i] == '"') {
            std::string tmp;
            return parse_string(tmp);
        }
        if (s[i] == 'n') return parse_literal("null");
        if (s[i] == 't') return parse_literal("true");
        if (s[i] == 'f') return parse_literal("false");
        if (s[i] == '-' || (s[i] >= '0' && s[i] <= '9')) {
            if (s[i] == '-') ++i;
            if (i >= s.size() || s[i] < '0' || s[i] > '9') return fail("json: bad number");
            while (i < s.size() && ((s[i] >= '0' && s[i] <= '9') || s[i] == '.' || s[i] == 'e' || s[i] == 'E' || s[i] == '+' || s[i] == '-')) ++i;
            return true;
        }
        if (s[i] == '{') {
            ++i;
            skip();
            if (i < s.size() && s[i] == '}') {
                ++i;
                return true;
            }
            while (i < s.size()) {
                skip();
                std::string k;
                if (!parse_string(k)) return false;
                skip();
                if (i >= s.size() || s[i] != ':') return fail("json: expected colon");
                ++i;
                if (!skip_value()) return false;
                skip();
                if (i < s.size() && s[i] == ',') {
                    ++i;
                    continue;
                }
                if (i < s.size() && s[i] == '}') {
                    ++i;
                    return true;
                }
                return fail("json: expected comma or end of object");
            }
            return fail("unexpected end of JSON input");
        }
        if (s[i] == '[') {
            ++i;
            skip();
            if (i < s.size() && s[i] == ']') {
                ++i;
                return true;
            }
            while (i < s.size()) {
                if (!skip_value()) return false;
                skip();
                if (i < s.size() && s[i] == ',') {
                    ++i;
                    continue;
                }
                if (i < s.size() && s[i] == ']') {
                    ++i;
                    return true;
                }
                return fail("json: expected comma or end of array");
            }
            return fail("unexpected end of JSON input");
        }
        return fail("json: invalid character");
    }
    const char* field(const std::string& key) {
        const char* names[] = {"Action", "Topic", "Data", "Page", "Source", "Evidence", "DataPath", "PagePath"};
        for (const char* n : names)
            if (eq_fold(key, n)) return n;
        return nullptr;
    }
    bool parse_evidence(std::map<std::string, std::string>& ev) {
        skip();
        if (i >= s.size() || s[i] != '{') return fail("json: cannot unmarshal evidence");
        ++i;
        skip();
        ev.clear();
        if (i < s.size() && s[i] == '}') {
            ++i;
            return true;
        }
        while (i < s.size()) {
            skip();
            std::string k;
            if (!parse_string(k)) return false;
            skip();
            if (i >= s.size() || s[i] != ':') return fail("json: expected colon");
            ++i;
            skip();
            if (i < s.size() && s.compare(i, 4, "null") == 0) {
                i += 4;
                ev[k] = "";
            } else {
                std::string v;
                if (!parse_string(v)) return fail(error.empty() ? "json: cannot unmarshal evidence value" : error);
                ev[k] = std::move(v);
            }
            skip();
            if (i < s.size() && s[i] == ',') {
                ++i;
                continue;
            }
            if (i < s.size() && s[i] == '}') {
                ++i;
                return true;
            }
            return fail("json: expected comma or end of object");
        }
        return fail("unexpected end of JSON input");
    }
    bool parse_request(Request& r) {
        skip();
        if (i >= s.size()) return fail("unexpected end of JSON input");
        if (s[i] != '{') return fail("json: cannot unmarshal into request");
        ++i;
        skip();
        if (i < s.size() && s[i] == '}') {
            ++i;
            return true;
        }
        while (i < s.size()) {
            skip();
            std::string key;
            if (!parse_string(key)) return false;
            skip();
            if (i >= s.size() || s[i] != ':') return fail("json: expected colon");
            ++i;
            skip();
            const char* name = field(key);
            if (!name) {
                error = "json: unknown field " + go_quote(key);
                return false;
            }
            if (std::string(name) == "Evidence") {
                if (i < s.size() && s.compare(i, 4, "null") == 0) {
                    i += 4;
                    r.evidence.clear();
                } else if (!parse_evidence(r.evidence)) return false;
            } else if (i < s.size() && s.compare(i, 4, "null") == 0) {
                i += 4;
                if (std::string(name) == "Page") r.page.reset();
            } else if (s[i] == '"') {
                std::string v;
                if (!parse_string(v)) return false;
                if (std::string(name) == "Action") r.action = std::move(v);
                else if (std::string(name) == "Topic") r.topic = std::move(v);
                else if (std::string(name) == "Data") r.data = std::move(v);
                else if (std::string(name) == "Page") r.page = std::move(v);
                else if (std::string(name) == "Source") r.source = std::move(v);
                else if (std::string(name) == "DataPath") r.data_path = std::move(v);
                else if (std::string(name) == "PagePath") r.page_path = std::move(v);
                else return fail("json: cannot unmarshal into " + std::string(name));
            } else {
                return fail("json: cannot unmarshal into " + std::string(name));
            }
            skip();
            if (i < s.size() && s[i] == ',') {
                ++i;
                continue;
            }
            if (i < s.size() && s[i] == '}') {
                ++i;
                return true;
            }
            return fail("json: expected comma or end of object");
        }
        return fail("unexpected end of JSON input");
    }
};

int mcp_impl(const std::string& input, std::string& out, std::string& err, const std::string& project) {
    if (input.size() > kPathLimit) {
        err += "Roadmap request exceeds 1 MiB or could not be read\n";
        return kExitRefused;
    }
    Request r;
    Json js(input);
    if (!js.parse_request(r)) {
        err += "Invalid roadmap request (" + (js.error.empty() ? std::string("invalid JSON") : js.error) +
               "): nexus_roadmap takes action, topic, data, dataPath, page, pagePath, source and evidence\n";
        return kExitRefused;
    }
    r.project = project;
    auto got = request_result(std::move(r));
    if (!got.second.empty()) {
        err += got.second;
        if (err.empty() || err.back() != '\n') err.push_back('\n');
        return kExitRefused;
    }
    if (got.first.size() > 4 * kPathLimit) {
        err += "Rendered roadmap exceeds 4 MiB\n";
        return kExitRefused;
    }
    out += got.first;
    return kExitOk;
}

}  // namespace

int roadmap_mcp(const std::string& input, std::string& out, std::string& err, const std::string& project) {
    return mcp_impl(input, out, err, project);
}
