#include "roots.h"

#include <algorithm>
#include <array>
#include <utility>

namespace nexus::guards {

const std::string_view kRootRule =
    "nexus forbids any command that acts on the root directory, the home directory, /Users, /Volumes, /Library, "
    "/System or a directory above your own (find, ls, du, stat, cd, globs such as /*, and mdfind anywhere): such a "
    "walk reaches private folders and puts up macOS privacy prompts. Locate a program with `command -v <name>` or a "
    "known path, and search only inside your own directory or /tmp.";

namespace {

constexpr std::array<std::string_view, 8> kForbiddenRoots = {"/",       "/Users", "/Volumes", "/Library",
                                                             "/System", "/home",  "/private", "/private/var"};

template <std::size_t N>
bool one_of(std::string_view w, const std::array<std::string_view, N>& list) {
    return std::find(list.begin(), list.end(), w) != list.end();
}

bool starts(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

bool name_start(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
bool name_char(char c) { return name_start(c) || (c >= '0' && c <= '9'); }
bool py_space(char c) { return c == ' ' || (c >= '\t' && c <= '\r') || (c >= '\x1c' && c <= '\x1f'); }

// roots.py _HEREDOC at `i` (which is at "<<"): the delimiter's name and where the match ends, or false.
bool heredoc_at(std::string_view line, std::size_t i, std::string& name, std::size_t& end) {
    std::size_t p = i + 2;
    if (p < line.size() && line[p] == '-') ++p;
    while (p < line.size() && py_space(line[p])) ++p;
    if (p < line.size() && (line[p] == '\'' || line[p] == '"')) ++p;
    if (p >= line.size() || !name_start(line[p])) return false;
    const std::size_t from = p;
    while (p < line.size() && name_char(line[p])) ++p;
    name.assign(line.substr(from, p - from));
    if (p < line.size() && (line[p] == '\'' || line[p] == '"')) ++p;
    end = p;
    return true;
}

// Where the here-document's body ends, from the newline at `i`: the place of the newline that ends its last line (the
// line that is the name alone, blanks around it), or the line's end.
std::size_t heredoc_end(std::string_view line, std::size_t i, const std::string& name) {
    auto blanks = [&](std::size_t p) {
        while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
        return p;
    };
    for (std::size_t nl = i; nl != std::string_view::npos && nl < line.size(); nl = line.find('\n', nl + 1)) {
        std::size_t p = blanks(nl + 1);
        if (!starts(line.substr(p), name)) continue;
        p = blanks(p + name.size());
        if (p == line.size()) return p;
        if (line[p] == '\n') return p;
    }
    return line.size();
}

// roots.py without_scripts: a script tool's words less its program text, which is no path.
std::vector<std::string> without_scripts(const std::string& name, std::vector<std::string> args) {
    static constexpr std::array<std::string_view, 4> kAwk = {"awk", "gawk", "mawk", "nawk"};
    static constexpr std::array<std::string_view, 2> kSed = {"sed", "gsed"};
    const bool awk = one_of(name, kAwk), sed = one_of(name, kSed);
    if (!awk && !sed) return args;
    auto long_option = [&](const std::string& w) -> std::string {
        if (sed) return w == "--expression" ? "-e" : w == "--file" ? "-f" : std::string();
        return w == "--file" || w == "--exec" ? "-f" : w == "--source" ? "-e" : w == "--field-separator" ? "-F"
               : w == "--assign"              ? "-v"
                                              : std::string();
    };
    std::vector<std::string> out;
    bool program = true, options = true;
    std::size_t i = 0;
    while (i < args.size()) {
        const std::string& w = args[i++];
        if (options && w == "--") {
            options = false;
            continue;
        }
        if (options && w.size() > 1 && w[0] == '-') {
            std::string flag = w.substr(0, 2);
            bool attached = w.size() > 2;
            if (starts(w, "--")) {
                const std::size_t eq = w.find('=');
                const std::string known = long_option(w.substr(0, eq));
                flag = known.empty() ? w : known;
                attached = eq != std::string::npos;
            }
            const bool is_file = flag == "-f" || (awk && flag == "-E");
            const bool is_text = flag == "-e" || (awk && (flag == "-F" || flag == "-v"));
            if (is_file || flag == "-e") program = false;
            if (is_text) {
                if (!attached) ++i;
                continue;
            }
            out.push_back(w);
            if (is_file && !attached && i < args.size()) out.push_back(args[i++]);
            if (sed && w == "-i" && i < args.size() && args[i].empty()) ++i;
            continue;
        }
        if (program) {
            program = false;
            continue;
        }
        out.push_back(w);
    }
    return out;
}

// roots.py _path_of: the path a word spells, a glob's fixed part, or nothing when the word is no path by its spelling.
std::optional<std::string> path_of(const std::string& word) {
    std::string w = word;
    const std::size_t eq = w.find('=');
    if (!w.empty() && w[0] == '-' && eq != std::string::npos && eq > 0) w = w.substr(eq + 1);
    if (!(starts(w, "/") || starts(w, "~") || starts(w, ".") || starts(w, "$HOME") || starts(w, "${HOME}"))) {
        return std::nullopt;
    }
    const std::size_t glob = w.find_first_of("*?[");
    if (glob != std::string::npos) {
        const std::string fixed = w.substr(0, glob);
        if (!fixed.empty() && fixed.back() == '/') {
            w = fixed == "/" ? "/" : fixed.substr(0, fixed.size() - 1);
        } else {
            const std::size_t slash = fixed.rfind('/');
            if (slash == std::string::npos) return std::string();
            std::string head = fixed.substr(0, slash + 1);
            if (head.find_first_not_of('/') != std::string::npos) {
                while (!head.empty() && head.back() == '/') head.pop_back();
            }
            w = head;
        }
    }
    return w;
}

}  // namespace

std::vector<std::vector<std::string>> root_rule_commands(std::string_view line) {
    std::vector<std::vector<std::string>> out;
    std::vector<std::string> words;
    std::string word, heredoc;
    bool in_word = false, waiting = false;
    auto flush = [&]() {
        if (in_word) words.push_back(word);
        word.clear();
        in_word = false;
    };
    auto end = [&]() {
        flush();
        if (!words.empty()) out.push_back(std::move(words));
        words.clear();
    };
    std::size_t i = 0;
    while (i < line.size()) {
        const char c = line[i];
        if (c == '\n' && waiting) {
            end();
            i = heredoc_end(line, i, heredoc);
            waiting = false;
            continue;
        }
        if (c == '\\' && i + 1 < line.size()) {
            word += line[++i];
            in_word = true;
        } else if (c == '\'' || c == '"') {
            const std::size_t close = line.find(c, i + 1);
            const std::size_t stop = close == std::string_view::npos ? line.size() : close;
            word.append(line.substr(i + 1, stop - i - 1));
            in_word = true;
            i = stop;
        } else if (c == '<' && line.substr(i + 1, 1) == "<" && line.substr(i + 2, 1) != "<") {
            flush();
            std::size_t past = 0;
            if (heredoc_at(line, i, heredoc, past)) {
                waiting = true;
                i = past - 1;
            } else {
                ++i;
            }
        } else if (c == ';' || c == '&' || c == '|' || c == '(' || c == ')' || c == '\n') {
            end();
        } else if (c == ' ' || c == '\t') {
            flush();
        } else {
            word += c;
            in_word = true;
        }
        ++i;
    }
    end();
    return out;
}

std::optional<std::string> root_refusal(std::string_view line, const std::string& cwd, const std::string& ai_dir,
                                        const std::string& home, const RealPath& realpath,
                                        const std::function<bool()>& stop) {
    static constexpr std::array<std::string_view, 5> kSearch = {"grep", "egrep", "fgrep", "rg", "ag"};
    const std::string own = realpath(ai_dir).value_or(ai_dir);
    const std::string real_home = realpath(home).value_or(home);
    auto forbidden = [&](const std::string& at) {
        if (one_of(at, kForbiddenRoots) || at == home || at == real_home) return true;
        return at != own && (at == "/" || starts(own, at + "/"));
    };
    auto refuse = [](const std::string& what) {
        return std::optional<std::string>(std::string(kRootRule) + " (refused: " + what + ")");
    };

    std::string here = landing(cwd, "/", home, realpath);
    if (forbidden(here)) return refuse("the command would run in " + here);
    for (const std::vector<std::string>& words : root_rule_commands(line)) {
        if (stop && stop()) return refuse("its reading was ended");
        const std::string name = basename_posix(words[0]);
        if (name == "mdfind") return refuse("mdfind searches the whole machine");
        if (name == "cd" || name == "pushd") {
            std::string target = "~";
            for (std::size_t k = 1; k < words.size(); ++k) {
                if (!starts(words[k], "-")) {
                    target = words[k];
                    break;
                }
            }
            const std::string at = landing(target, here, home, realpath);
            if (forbidden(at)) {
                std::string said;
                for (const std::string& w : words) said += (said.empty() ? "" : " ") + w;
                return refuse(said + " goes to " + at);
            }
            // Past any path there can be the shell stays where it is, and so does this.
            if (at.size() <= 4096) here = at;
            continue;
        }
        std::vector<std::string> args = without_scripts(name, {words.begin() + 1, words.end()});
        if (one_of(name, kSearch) && std::find(args.begin(), args.end(), "-e") == args.end()) {
            const auto first = std::find_if(args.begin(), args.end(), [](const std::string& w) { return !starts(w, "-"); });
            if (first != args.end()) args.erase(first);
        }
        for (const std::string& w : args) {
            std::optional<std::string> p = path_of(w);
            if (!p.has_value()) {
                if (starts(w, "-") || w.find('=') != std::string::npos || !realpath(here + "/" + w).has_value()) continue;
                p = w;
            }
            const std::string at = landing(*p, here, home, realpath);
            if (forbidden(at)) return refuse(w + " is " + at);
        }
    }
    return std::nullopt;
}

}  // namespace nexus::guards
