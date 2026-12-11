#include "roots.h"
#include "wall.h"

#include <cstdlib>

namespace nexus::nova {

const std::string_view kRootRule =
    "nexus forbids any command that acts on the root directory, the home directory, /Users, /Volumes, "
    "/Library, /System or a directory above your own (find, ls, du, stat, cd, globs such as /*, and mdfind anywhere): "
    "such a walk reaches private folders and puts up macOS privacy prompts. Locate a program with `command -v <name>` "
    "or a known path, and search only inside your own directory or /tmp.";

namespace {

constexpr std::string_view kFirmlink = "/System/Volumes/Data";

const std::vector<std::string_view>& forbiddenRoots() {
    static const std::vector<std::string_view> kRoots = {
        "/", "/Users", "/Volumes", "/Library", "/System", "/home", "/private", "/private/var",
    };
    return kRoots;
}

bool isSearchTool(std::string_view name) {
    return name == "grep" || name == "egrep" || name == "fgrep" || name == "rg" || name == "ag";
}

bool isShell(std::string_view name) {
    return name == "sh" || name == "bash" || name == "zsh" || name == "dash";
}

bool isGoSpace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

bool isIdentStart(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool isIdentChar(char c) {
    return isIdentStart(c) || (c >= '0' && c <= '9');
}

// Matches ^<<-?\s*['"]?([A-Za-z_][A-Za-z0-9_]*)['"]? at pos.
bool matchHeredocAt(std::string_view s, std::size_t pos, std::string& delim, std::size_t& matchLen) {
    if (pos + 2 > s.size() || s[pos] != '<' || s[pos + 1] != '<') {
        return false;
    }
    std::size_t p = pos + 2;
    if (p < s.size() && s[p] == '-') {
        ++p;
    }
    while (p < s.size() && isGoSpace(s[p])) {
        ++p;
    }
    if (p < s.size() && (s[p] == '\'' || s[p] == '"')) {
        ++p;
    }
    if (p >= s.size() || !isIdentStart(s[p])) {
        return false;
    }
    const std::size_t start = p;
    while (p < s.size() && isIdentChar(s[p])) {
        ++p;
    }
    delim.assign(s.substr(start, p - start));
    if (p < s.size() && (s[p] == '\'' || s[p] == '"')) {
        ++p;
    }
    matchLen = p - pos;
    return true;
}

// Matches \n[\t ]*<heredoc>[\t ]*(\n|$) starting at pos (where s[pos] == '\n').
// Returns the index one past the end of the match (matching Go's m[1]), or npos if not found.
std::size_t findHeredocCloseEnd(std::string_view s, std::size_t pos, std::string_view delim) {
    while (pos < s.size()) {
        const std::size_t nl = s.find('\n', pos);
        if (nl == std::string_view::npos) {
            return std::string_view::npos;
        }
        std::size_t p = nl + 1;
        while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) {
            ++p;
        }
        if (p + delim.size() <= s.size() && s.substr(p, delim.size()) == delim) {
            p += delim.size();
            while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) {
                ++p;
            }
            if (p == s.size()) {
                return p;
            }
            if (s[p] == '\n') {
                return p + 1;
            }
        }
        pos = nl + 1;
    }
    return std::string_view::npos;
}

std::string joinSpaceWords(const std::vector<std::string>& words) {
    std::string out;
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (i > 0) {
            out.push_back(' ');
        }
        out.append(words[i]);
    }
    return out;
}

}  // namespace

std::vector<std::vector<std::string>> simpleCommands(std::string_view line) {
    std::vector<std::vector<std::string>> out;
    std::vector<std::string> words;
    std::string word;
    bool inWord = false;
    std::string heredoc;

    auto flush = [&]() {
        if (inWord) {
            words.push_back(std::move(word));
        }
        word.clear();
        inWord = false;
    };
    auto end = [&]() {
        flush();
        if (!words.empty()) {
            out.push_back(std::move(words));
        }
        words.clear();
    };

    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\n' && !heredoc.empty()) {
            end();
            const std::size_t closeEnd = findHeredocCloseEnd(line, i, heredoc);
            if (closeEnd == std::string_view::npos) {
                i = line.size();
            } else {
                i = closeEnd - 1;
            }
            heredoc.clear();
            continue;
        }
        if (c == '\\' && i + 1 < line.size()) {
            ++i;
            word.push_back(line[i]);
            inWord = true;
        } else if (c == '\'' || c == '"') {
            std::size_t stop = line.find(c, i + 1);
            if (stop == std::string_view::npos) {
                stop = line.size();
            }
            word.append(line.substr(i + 1, stop - (i + 1)));
            inWord = true;
            i = stop;
        } else if (c == '<' && i + 1 < line.size() && line[i + 1] == '<' &&
                   (i + 2 >= line.size() || line[i + 2] != '<')) {
            flush();
            std::string delim;
            std::size_t mlen = 0;
            if (matchHeredocAt(line, i, delim, mlen)) {
                heredoc = std::move(delim);
                i += mlen - 1;
            } else {
                ++i;
            }
        } else if (c == ';' || c == '&' || c == '|' || c == '(' || c == ')' || c == '\n') {
            end();
        } else if (c == ' ' || c == '\t') {
            flush();
        } else {
            word.push_back(c);
            inWord = true;
        }
    }
    end();
    return out;
}

std::string landing(std::string_view raw, std::string_view cwd, std::string_view home, const RealpathFn& realpathFn) {
    std::string p(raw);
    for (std::string_view h : {"${HOME}", "$HOME", "~"}) {
        if (p == h || startsWith(p, std::string(h) + "/")) {
            p = std::string(home) + p.substr(h.size());
            break;
        }
    }
    if (!isAbs(p)) {
        if (cwd.empty()) {
            p = cleanPath(p);
        } else if (p.empty()) {
            p = std::string(cwd);
        } else {
            p = std::string(cwd) + "/" + p;
        }
    }
    std::string at = cleanPath(p);
    if (realpathFn) {
        if (auto r = realpathFn(at)) {
            at = *r;
        }
    }
    if (at == kFirmlink) {
        return "/";
    }
    if (startsWith(at, std::string(kFirmlink) + "/")) {
        at = at.substr(kFirmlink.size());
    }
    return at;
}

std::optional<std::string> pathOf(std::string_view word) {
    std::string_view w = word;
    if (startsWith(w, "-")) {
        const std::size_t eq = w.find('=');
        if (eq != std::string_view::npos && eq > 0) {
            w = w.substr(eq + 1);
        }
    }
    const bool like = !w.empty() &&
                      (w[0] == '/' || w[0] == '~' || w[0] == '.' || startsWith(w, "$HOME") || startsWith(w, "${HOME}"));
    if (!like) {
        return std::nullopt;
    }
    const std::size_t g = w.find_first_of("*?[");
    if (g != std::string_view::npos) {
        const std::string_view fixed = w.substr(0, g);
        if (fixed == "/") {
            return std::string("/");
        }
        if (!fixed.empty() && fixed.back() == '/') {
            return std::string(fixed.substr(0, fixed.size() - 1));
        }
        if (fixed.empty()) {
            return std::string(".");
        }
        return dirName(fixed);
    }
    return std::string(w);
}

std::string rootRefusal(std::string_view line, std::string_view cwd, std::string_view aiDir, std::string_view home,
                        const RealpathFn& realpathFn) {
    auto resolve = [&](std::string_view p) -> std::string {
        std::string s(p);
        if (realpathFn) {
            if (auto r = realpathFn(s)) {
                return *r;
            }
        }
        return s;
    };
    const std::string own = resolve(aiDir);
    const std::string realHome = resolve(home);

    auto forbidden = [&](const std::string& at) -> bool {
        for (std::string_view fr : forbiddenRoots()) {
            if (at == fr) {
                return true;
            }
        }
        if (at == home || at == realHome) {
            return true;
        }
        return at != own && (at == "/" || startsWith(own, at + "/"));
    };
    auto refuse = [](std::string_view what) -> std::string {
        return std::string(kRootRule) + " (refused: " + std::string(what) + ")";
    };

    std::string here = landing(cwd, "/", home, realpathFn);
    if (forbidden(here)) {
        return refuse("the command would run in " + here);
    }

    for (const auto& words : simpleCommands(line)) {
        const std::string name = baseName(words[0]);
        if (name == "mdfind") {
            return refuse("mdfind searches the whole machine");
        }
        if (name == "cd" || name == "pushd") {
            std::string target = "~";
            for (std::size_t i = 1; i < words.size(); ++i) {
                if (!startsWith(words[i], "-")) {
                    target = words[i];
                    break;
                }
            }
            const std::string at = landing(target, here, home, realpathFn);
            if (forbidden(at)) {
                return refuse(joinSpaceWords(words) + " goes to " + at);
            }
            here = at;
            continue;
        }

        std::vector<std::string> args(words.begin() + 1, words.end());
        bool hasDashE = false;
        for (const auto& a : args) {
            if (a == "-e") {
                hasDashE = true;
                break;
            }
        }
        if (isSearchTool(name) && !hasDashE) {
            for (std::size_t k = 0; k < args.size(); ++k) {
                if (!startsWith(args[k], "-")) {
                    args.erase(args.begin() + static_cast<std::ptrdiff_t>(k));
                    break;
                }
            }
        }
        for (const auto& w : args) {
            auto p = pathOf(w);
            if (!p.has_value()) {
                if (startsWith(w, "-") || w.find('=') != std::string::npos) {
                    continue;
                }
                if (!realpathFn || !realpathFn(joinPath(here, w)).has_value()) {
                    continue;
                }
                p = w;
            }
            const std::string at = landing(*p, here, home, realpathFn);
            if (forbidden(at)) {
                return refuse(w + " is " + at);
            }
        }
    }
    return {};
}

std::string argvRefusal(const std::vector<std::string>& argv, std::string_view cwd, std::string_view aiDir,
                        std::string_view home, const RealpathFn& realpathFn) {
    if (argv.empty()) {
        return {};
    }
    if (isShell(baseName(argv[0]))) {
        for (std::size_t i = 1; i + 1 < argv.size(); ++i) {
            if (startsWith(argv[i], "-") && argv[i].find('c') != std::string::npos && !startsWith(argv[i], "--")) {
                return rootRefusal(argv[i + 1], cwd, aiDir, home, realpathFn);
            }
        }
    }
    std::string joined;
    for (std::size_t i = 0; i < argv.size(); ++i) {
        if (i > 0) {
            joined.push_back(' ');
        }
        joined.push_back('\'');
        for (char ch : argv[i]) {
            if (ch != '\'') {
                joined.push_back(ch);
            }
        }
        joined.push_back('\'');
    }
    return rootRefusal(joined, cwd, aiDir, home, realpathFn);
}

std::vector<std::string> runArgv(const std::vector<std::string>& args) {
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--") {
            return std::vector<std::string>(args.begin() + static_cast<std::ptrdiff_t>(i + 1), args.end());
        }
    }
    return {};
}

std::string homeOf(const std::vector<std::string>& env) {
    return envValue(env, "HOME");
}

std::string runDir(std::string_view dir) {
    if (!dir.empty()) {
        return std::string(dir);
    }
    const char* tmp = std::getenv("TMPDIR");
    if (tmp == nullptr || tmp[0] == '\0') {
        return "/tmp";
    }
    std::string out(tmp);
    while (out.size() > 1 && out.back() == '/') {
        out.pop_back();
    }
    return out;
}

}  // namespace nexus::nova
