#include "shell_words.h"

#include <algorithm>
#include <stdexcept>

namespace nexus::guards {

namespace {

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
bool is_name_start(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
bool is_name_char(char c) { return is_name_start(c) || (c >= '0' && c <= '9'); }

/**
 * A here-document's start at `at` (v1: /^<<-?\s*['"]?([A-Za-z_][A-Za-z0-9_]*)['"]?/): the length of `<<` and its word,
 * and the delimiter. The delimiter is the whole word, unquoted, as the shell takes it (`<<X-Y` ends at X-Y, `<<"X"Y` at
 * XY, `<<\EOF` at EOF).
 * As in v1, a word that does not start with a name starts none: what follows is read as commands.
 */
bool heredoc_start(std::string_view line, size_t at, size_t& out_len, std::string& out_delim) {
    size_t j = at + 2;  // past "<<"
    if (j < line.size() && line[j] == '-') ++j;
    while (j < line.size() && (line[j] == ' ' || line[j] == '\t')) ++j;
    std::string delim;
    while (j < line.size()) {
        const char ch = line[j];
        if (is_space(ch) || ch == ';' || ch == '&' || ch == '|' || ch == '<' || ch == '>' || ch == '(' || ch == ')') break;
        if (ch == '\'' || ch == '"') {
            const size_t close = line.find(ch, j + 1);
            if (close == std::string_view::npos) return false;
            delim.append(line.substr(j + 1, close - (j + 1)));
            j = close + 1;
        } else if (ch == '\\' && j + 1 < line.size()) {
            delim += line[j + 1];
            j += 2;
        } else {
            delim += ch;
            ++j;
        }
    }
    if (delim.empty() || !is_name_start(delim[0])) return false;
    out_delim = delim;
    out_len = j - at;
    return true;
}

/** $'...': the text of an ANSI-C quoted string from `from` (just past its opening quote), and where it closes. */
std::string ansi_c_quoted(std::string_view line, size_t from, size_t& close) {
    std::string out;
    const auto hex = [](char h) -> int {
        if (h >= '0' && h <= '9') return h - '0';
        if (h >= 'a' && h <= 'f') return h - 'a' + 10;
        if (h >= 'A' && h <= 'F') return h - 'A' + 10;
        return -1;
    };
    const auto utf8 = [&out](unsigned long cp) {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | ((cp >> 18) & 0x07));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    };
    size_t j = from;
    while (j < line.size() && line[j] != '\'') {
        if (line[j] != '\\' || j + 1 >= line.size()) {
            out += line[j++];
            continue;
        }
        const char e = line[j + 1];
        j += 2;
        switch (e) {
            case 'a': out += '\a'; break;
            case 'b': out += '\b'; break;
            case 'e': case 'E': out += '\x1b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'v': out += '\v'; break;
            case '\\': case '\'': case '"': case '?': out += e; break;
            case 'c':
                // Never the closing quote: the shells end the string there whatever comes before it.
                // A backslash there takes the character after it too.
                if (j + 1 < line.size() && line[j] == '\\') ++j;
                else if (j < line.size() && line[j] == '\'') break;
                if (j < line.size()) out += static_cast<char>(line[j++] & 0x1F);
                break;
            case 'x': case 'u': case 'U': {
                const int most = e == 'x' ? 2 : e == 'u' ? 4 : 8;
                unsigned long v = 0;
                int n = 0;
                while (n < most && j < line.size() && hex(line[j]) >= 0) v = v * 16 + static_cast<unsigned long>(hex(line[j++])), ++n;
                if (n == 0) {
                    out += '\\';
                    out += e;
                } else if (e == 'x') {
                    out += static_cast<char>(v);
                } else {
                    utf8(v);
                }
                break;
            }
            default:
                if (e >= '0' && e <= '7') {
                    unsigned v = static_cast<unsigned>(e - '0');
                    for (int n = 1; n < 3 && j < line.size() && line[j] >= '0' && line[j] <= '7'; ++n) v = v * 8 + static_cast<unsigned>(line[j++] - '0');
                    out += static_cast<char>(v & 0xFF);
                } else {
                    out += '\\';  // an escape bash does not know keeps its backslash
                    out += e;
                }
        }
    }
    close = j;
    return out;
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

std::vector<SimpleCommand> simple_commands(std::string_view line, bool read_comments) {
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
            // A line continuation: the shell drops backslash-newline, joining the lines.
            ++i;
        } else if (c == '\\' && i + 1 < line.size()) {
            word += line[++i];
            in_word = true;
        } else if (c == '$' && i + 1 < line.size() && line[i + 1] == '$') {
            // The shell's own pid. Whether the second $ then opens a $'...' differs between shells:
            // such a line is refused as one that cannot be checked (judge.cpp).
            if (i + 2 < line.size() && line[i + 2] == '\'') throw std::invalid_argument("$$'");
            word += "$$";
            in_word = true;
            ++i;
        } else if (c == '$' && i + 1 < line.size() && line[i + 1] == '\'') {
            // $'...', ANSI-C quoting: \' does not close it, and its escapes are the characters they spell.
            size_t close = 0;
            word.append(ansi_c_quoted(line, i + 2, close));
            in_word = true;
            i = close;
        } else if (c == '$' && i + 1 < line.size() && line[i + 1] == '"') {
            continue;  // $"...", a translated string: the double-quoted text it is
        } else if (c == '\'') {
            const size_t close = line.find(c, i + 1);
            const size_t stop = close == std::string_view::npos ? line.size() : close;
            word.append(line.substr(i + 1, stop - (i + 1)));
            in_word = true;
            i = stop;
        } else if (c == '"') {
            // Inside double quotes a backslash escapes " and \ (so \" does not close them), and backslash-newline is
            // dropped. Before $ and ` it is kept, as the words have always carried it; before anything else it is itself.
            size_t j = i + 1;
            while (j < line.size() && line[j] != '"') {
                if (line[j] == '\\' && j + 1 < line.size()) {
                    const char n = line[j + 1];
                    if (n == '\n') {
                        j += 2;
                        continue;
                    }
                    if (n == '"' || n == '\\') {
                        word += n;
                        j += 2;
                        continue;
                    }
                }
                word += line[j++];
            }
            in_word = true;
            i = j;
        } else if (c == '#' && !in_word && !read_comments) {
            // A comment, dropped as bash drops it: to the end of its line (the newline ends the command).
            const size_t nl = line.find('\n', i);
            i = (nl == std::string_view::npos ? line.size() : nl) - 1;
        } else if (c == '#' && !in_word) {
            in_comment = true;
            word += c;
            in_word = true;
        } else if (c == '<' && i + 2 < line.size() && line[i + 1] == '<' && line[i + 2] == '<') {
            // A here-string, <<<: its word is the text, and no here-document starts.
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
        {"sudo", "-u -g -C -D -h -p -r -t -U -T -R --user --group --close-from --chdir --host --prompt --role --type --other-user "
                 "--command-timeout --chroot"},
        {"env", "-u -C -P --unset --chdir"},
        {"nice", "-n --adjustment"},
        {"xargs", "-I -J -L -R -S -n -P -s -E -d -a --max-args --max-procs --max-chars --delimiter --arg-file"},
        {"ionice", "-c -n -p -P -u --class --classdata"},
        {"stdbuf", "-i -o -e"},
        {"caffeinate", "-t -w"},
        {"exec", "-a"},
        {"timeout", "-s -k --signal --kill-after"},
        {"gtimeout", "-s -k --signal --kill-after"},
    };
    const auto listed = [prefix](std::string_view name) {
        for (const auto& v : kValued) {
            if (v.prefix != prefix) continue;
            size_t at = 0;
            while (at < v.options.size()) {
                size_t sp = v.options.find(' ', at);
                if (sp == std::string_view::npos) sp = v.options.size();
                if (v.options.substr(at, sp - at) == name) return true;
                at = sp + 1;
            }
        }
        return false;
    };
    if (option.size() < 2 || option[0] != '-' || option[1] == '-') return listed(option);
    // A cluster (-nu): its first letter that takes a value takes the rest of the word, or the next word when it is last.
    for (size_t j = 1; j < option.size(); ++j) {
        const char name[2] = {'-', option[j]};
        if (listed(std::string_view(name, 2))) return j + 1 == option.size();
        // GNU xargs's -i, -e and -l take a value only in the same word (-iP): what follows is no option letter.
        if (prefix == "xargs" && (option[j] == 'i' || option[j] == 'e' || option[j] == 'l')) return false;
    }
    return false;
}

std::string without_comments(std::string_view line) {
    std::string out;
    out.reserve(line.size());
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\\' && i + 1 < line.size()) {
            out += c;
            out += line[++i];
        } else if (c == '$' && i + 1 < line.size() && line[i + 1] == '$') {
            out += "$$";
            ++i;
        } else if (c == '\'' || c == '"' || (c == '$' && i + 1 < line.size() && line[i + 1] == '\'')) {
            // A quoted string is copied whole: in '...' nothing escapes, in "..." and $'...' a backslash does.
            const bool ansi = c == '$';
            if (ansi) out += line[i++];
            const char q = line[i];
            out += q;
            size_t j = i + 1;
            while (j < line.size() && line[j] != q) {
                if (line[j] == '\\' && q == '"' && j + 1 < line.size()) out += line[j++];
                if (line[j] == '\\' && ansi && j + 1 < line.size()) out += line[j++];
                out += line[j++];
            }
            if (j < line.size()) out += line[j];
            i = j;
        } else if (c == '#' && (i == 0 || is_space(line[i - 1]) || line[i - 1] == ';' || line[i - 1] == '&' ||
                                line[i - 1] == '|' || line[i - 1] == '(' || line[i - 1] == ')')) {
            const size_t nl = line.find('\n', i);
            if (nl == std::string_view::npos) break;
            i = nl - 1;
        } else {
            out += c;
        }
    }
    return out;
}

bool is_keyword(const std::string& w) {
    static const char* const k[] = {"do", "then", "else", "elif", "if", "while", "until", "!", "{", "}", "time"};
    for (const char* x : k) {
        if (w == x) return true;
    }
    return false;
}

size_t command_start(const std::vector<std::string>& words, std::vector<std::pair<std::string, std::string>>* assigns,
                     bool* via_xargs) {
    static const char* const kPrefixes[] = {"sudo",    "env",    "nice",     "nohup",     "command", "exec",
                                            "builtin", "noglob", "nocorrect", "time",     "xargs",   "caffeinate",
                                            "stdbuf",  "ionice", "chronic"};
    const auto is_prefix = [](const std::string& name) {
        for (const char* x : kPrefixes) {
            if (name == x) return true;
        }
        return false;
    };
    const auto is_assignment = [](const std::string& w, size_t& eq) {
        if (w.empty() || !is_name_start(w[0])) return false;
        eq = 1;
        while (eq < w.size() && is_name_char(w[eq])) ++eq;
        return eq < w.size() && w[eq] == '=';
    };
    size_t i = 0;
    while (i < words.size()) {
        const std::string& w = words[i];
        size_t eq = 0;
        if (is_assignment(w, eq)) {
            if (assigns != nullptr) assigns->emplace_back(w.substr(0, eq), w.substr(eq + 1));
            ++i;
            continue;
        }
        const std::string base = basename_posix(w);
        // A prefix before a keyword: `time` is both, and `time -p ssh` runs ssh, not -p.
        if (is_prefix(base)) {
            if (base == "xargs" && via_xargs != nullptr) *via_xargs = true;
            ++i;
            // env and sudo set any NAME=value, a shell's name or not (a.b=1), and sudo takes options after one too.
            const bool sets = base == "env" || base == "sudo";
            while (i < words.size()) {
                if (!words[i].empty() && words[i][0] == '-') {
                    // Each prefix has its own options that take a value.
                    if (prefix_option_takes_value(base, words[i])) ++i;
                } else if (sets && words[i].find('=') != std::string::npos) {
                    if (is_assignment(words[i], eq) && assigns != nullptr) {
                        assigns->emplace_back(words[i].substr(0, eq), words[i].substr(eq + 1));
                    }
                } else {
                    break;
                }
                ++i;
            }
            continue;
        }
        if (is_keyword(w)) {
            ++i;
            continue;
        }
        if (w == "function") {  // function NAME { ...: the body is the command
            i += 2;
            continue;
        }
        if (w == "coproc") {  // coproc cmd, or coproc NAME { cmd; }
            ++i;
            if (i + 1 < words.size() && words[i + 1] == "{") ++i;
            continue;
        }
        if (base == "timeout" || base == "gtimeout") {
            ++i;
            while (i < words.size() && words[i].size() > 0 && words[i][0] == '-') {
                if (prefix_option_takes_value(base, words[i])) ++i;
                ++i;
            }
            ++i;  // the duration
            continue;
        }
        break;
    }
    return std::min(i, words.size());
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
