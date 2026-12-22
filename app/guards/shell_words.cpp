#include "shell_words.h"

namespace nexus::guards {

namespace {

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
bool is_name_start(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
bool is_name_char(char c) { return is_name_start(c) || (c >= '0' && c <= '9'); }

/** v1: /^<<-?\s*['"]?([A-Za-z_][A-Za-z0-9_]*)['"]?/ on the text at `at`: the match's length and the delimiter. */
bool heredoc_start(std::string_view line, size_t at, size_t& out_len, std::string& out_delim) {
    size_t j = at + 2;  // past "<<"
    if (j < line.size() && line[j] == '-') ++j;
    while (j < line.size() && is_space(line[j])) ++j;
    if (j < line.size() && (line[j] == '\'' || line[j] == '"')) ++j;
    if (j >= line.size() || !is_name_start(line[j])) return false;
    const size_t name = j;
    while (j < line.size() && is_name_char(line[j])) ++j;
    out_delim = std::string(line.substr(name, j - name));
    if (j < line.size() && (line[j] == '\'' || line[j] == '"')) ++j;
    out_len = j - at;
    return true;
}

/**
 * v1: new RegExp(`\n[\t ]*DELIM[\t ]*(\n|$)`).exec(line.slice(from)): the index just past the match, or npos. The
 * delimiter is a name, so nothing in it needs escaping.
 */
size_t heredoc_close(std::string_view line, size_t from, const std::string& delim) {
    for (size_t k = from; k < line.size(); ++k) {
        if (line[k] != '\n') continue;
        size_t j = k + 1;
        while (j < line.size() && (line[j] == '\t' || line[j] == ' ')) ++j;
        if (line.compare(j, delim.size(), delim) != 0 || j + delim.size() > line.size()) continue;
        j += delim.size();
        while (j < line.size() && (line[j] == '\t' || line[j] == ' ')) ++j;
        if (j == line.size()) return j;
        if (line[j] == '\n') return j + 1;
    }
    return std::string_view::npos;
}

}  // namespace

std::vector<SimpleCommand> simple_commands(std::string_view line) {
    std::vector<SimpleCommand> out;
    std::vector<std::string> words;
    std::string word;
    bool in_word = false;
    std::optional<std::string> heredoc;
    // Open parentheses of an arithmetic expansion or command, $(( )) or (( )), whose << is a shift, not a
    // here-document (0 outside one).
    size_t arith_parens = 0;
    // A comment runs to the end of its line. Its words are still read as commands (an interactive zsh, `zsh -i -c`,
    // starts with comments off, and a backquote may close past a #), but a << in it starts no here-document.
    bool in_comment = false;
    auto flush = [&]() {
        if (in_word) words.push_back(word);
        word.clear();
        in_word = false;
    };
    auto end = [&]() {
        flush();
        if (!words.empty()) out.push_back(SimpleCommand{words});
        words.clear();
    };
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\n') in_comment = false;
        if (c == '\n' && heredoc.has_value()) {
            end();
            const size_t past = heredoc_close(line, i, *heredoc);
            i = past == std::string_view::npos ? line.size() : past - 1;
            heredoc.reset();
            continue;
        }
        if (c == '\\' && i + 1 < line.size() && line[i + 1] == '\n') {
            // A line continuation: the shell drops backslash-newline, joining the lines (v1 read `\⏎-F` as a word).
            ++i;
        } else if (c == '\\' && i + 1 < line.size()) {
            word += line[++i];
            in_word = true;
        } else if (c == '\'' || c == '"') {
            const size_t close = line.find(c, i + 1);
            const size_t stop = close == std::string_view::npos ? line.size() : close;
            std::string quoted(line.substr(i + 1, stop - (i + 1)));
            if (c == '"') {  // inside double quotes too, backslash-newline is dropped
                for (size_t at = quoted.find("\\\n"); at != std::string::npos; at = quoted.find("\\\n", at)) {
                    quoted.erase(at, 2);
                }
            }
            word.append(quoted);
            in_word = true;
            i = stop;
        } else if (c == '#' && !in_word) {
            in_comment = true;
            word += c;
            in_word = true;
        } else if (c == '<' && i + 2 < line.size() && line[i + 1] == '<' && line[i + 2] == '<') {
            // A here-string, <<<: its word is the text, and no here-document starts (v1 read <<x out of <<<x).
            flush();
            i += 2;
        } else if (c == '<' && i + 1 < line.size() && line[i + 1] == '<' && arith_parens == 0 && !in_comment) {
            flush();
            size_t len = 0;
            std::string delim;
            if (heredoc_start(line, i, len, delim)) {
                heredoc = delim;
                i += len - 1;
            } else {
                ++i;
            }
        } else if (c == ';' || c == '&' || c == '|' || c == '(' || c == ')' || c == '\n') {
            if (c == '(') {
                if (arith_parens > 0) {
                    ++arith_parens;
                } else if (i + 1 < line.size() && line[i + 1] == '(' &&
                           ((i > 0 && line[i - 1] == '$') || (words.empty() && !in_word))) {
                    arith_parens = 1;  // $(( or a command's ((: the second ( counts on
                }
            } else if (c == ')' && arith_parens > 0) {
                --arith_parens;
            }
            end();
        } else if (c == ' ' || c == '\t') {
            flush();
        } else {
            word += c;
            in_word = true;
        }
    }
    end();
    return out;
}

bool prefix_option_takes_value(std::string_view prefix, std::string_view option) {
    // Each prefix's own options with a separate value (sudo(8), env(1), nice(1), xargs(1), ionice(1), stdbuf(1),
    // caffeinate(8)); the rest take none.
    struct Valued {
        std::string_view prefix;
        std::string_view options;  // space-separated
    };
    static constexpr Valued kValued[] = {
        {"sudo", "-u -g -C -D -h -p -r -t -U -T --user --group --chdir --host --prompt --role --type --other-user"},
        {"env", "-u -C -P --unset --chdir"},
        {"nice", "-n --adjustment"},
        {"xargs", "-I -L -n -P -s -E -d -a --max-args --max-procs --max-chars --delimiter --arg-file"},
        {"ionice", "-c -n -p -P -u --class --classdata"},
        {"stdbuf", "-i -o -e"},
        {"caffeinate", "-t -w"},
        {"exec", "-a"},
    };
    for (const auto& v : kValued) {
        if (v.prefix != prefix) continue;
        size_t at = 0;
        while (at < v.options.size()) {
            size_t sp = v.options.find(' ', at);
            if (sp == std::string_view::npos) sp = v.options.size();
            if (v.options.substr(at, sp - at) == option) return true;
            at = sp + 1;
        }
    }
    return false;
}

RealPath spelled_realpath() {
    return [](const std::string& p) -> std::optional<std::string> { return p; };
}

std::string resolve_posix(const std::string& cwd, const std::string& p) {
    const std::string joined = !p.empty() && p[0] == '/' ? p : cwd + "/" + p;
    std::vector<std::string> parts;
    size_t i = 0;
    while (i <= joined.size()) {
        size_t slash = joined.find('/', i);
        if (slash == std::string::npos) slash = joined.size();
        const std::string part = joined.substr(i, slash - i);
        if (part == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        i = slash + 1;
    }
    std::string out;
    for (const auto& part : parts) out += "/" + part;
    return out.empty() ? "/" : out;
}

std::string basename_posix(std::string_view p) {
    size_t end = p.size();
    while (end > 1 && p[end - 1] == '/') --end;
    if (end == 1 && p[0] == '/') return "";
    const size_t slash = p.substr(0, end).rfind('/');
    return std::string(slash == std::string_view::npos ? p.substr(0, end) : p.substr(slash + 1, end - slash - 1));
}

std::string landing(const std::string& raw, const std::string& cwd, const std::string& home, const RealPath& realpath) {
    static const std::string kFirmlink = "/System/Volumes/Data";
    std::string p = raw;
    for (const std::string h : {"${HOME}", "$HOME", "~"}) {
        if (p == h || p.compare(0, h.size() + 1, h + "/") == 0) {
            p = home + p.substr(h.size());
            break;
        }
    }
    std::string at = resolve_posix(cwd, p);
    if (realpath) {
        if (const auto real = realpath(at)) at = *real;  // Not on disk: its spelling is where it lands.
    }
    if (at == kFirmlink) return "/";
    if (at.compare(0, kFirmlink.size() + 1, kFirmlink + "/") == 0) at = at.substr(kFirmlink.size());
    return at;
}

}  // namespace nexus::guards
