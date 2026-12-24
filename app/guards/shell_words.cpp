#include "shell_words.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <utility>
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
bool heredoc_start(std::string_view line, size_t at, size_t& out_len, std::string& out_delim, bool& out_quoted) {
    out_quoted = false;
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
            out_quoted = true;
            delim.append(line.substr(j + 1, close - (j + 1)));
            j = close + 1;
        } else if (ch == '\\' && j + 1 < line.size()) {
            out_quoted = true;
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
size_t heredoc_close(std::string_view line, size_t from, const std::string& delim, size_t& body_end) {
    body_end = line.size();
    for (size_t k = from; k < line.size(); ++k) {
        if (line[k] != '\n') continue;
        size_t j = k + 1;
        while (j < line.size() && (line[j] == '\t' || line[j] == ' ')) ++j;
        if (line.compare(j, delim.size(), delim) != 0 || j + delim.size() > line.size()) continue;
        j += delim.size();
        while (j < line.size() && (line[j] == '\t' || line[j] == ' ')) ++j;
        if (j != line.size() && line[j] != '\n') continue;
        body_end = k;
        return j == line.size() ? j : j + 1;
    }
    return std::string_view::npos;
}

/** The command substitutions in text the shell expands but does not split, as a here-document's body: $( ) and `...`. */
std::vector<std::string> substitutions_in(std::string_view text) {
    std::vector<std::string> out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\') {
            ++i;
        } else if (text[i] == '`') {
            size_t j = i + 1;
            while (j < text.size() && text[j] != '`') j += text[j] == '\\' ? 2 : 1;
            j = std::min(j, text.size());
            out.emplace_back(text.substr(i + 1, j - i - 1));
            i = j;
        } else if (text[i] == '$' && i + 1 < text.size() && text[i + 1] == '(') {
            // To the parenthesis that closes it, those in quotes not counted; with none, to the end.
            size_t depth = 1;
            size_t j = i + 2;
            for (; j < text.size() && depth > 0; ++j) {
                if (text[j] == '\\') {
                    ++j;
                } else if (text[j] == '\'' || text[j] == '"') {
                    const char q = text[j++];
                    while (j < text.size() && text[j] != q) j += q == '"' && text[j] == '\\' ? 2 : 1;
                } else {
                    depth += text[j] == '(' ? 1 : text[j] == ')' ? -1 : 0;
                }
            }
            j = std::min(j, text.size());
            out.emplace_back(text.substr(i + 2, j - i - 2 - (depth == 0 ? 1 : 0)));
            i = j - 1;
        }
    }
    return out;
}

/** Whether a word is a redirection (`>`, `2>>f`, `<f`, `>|`, `{fd}>f`); `alone`: its target is the next word. */
bool is_redirection(const std::string& w, bool& alone) {
    size_t i = 0;
    if (i < w.size() && w[i] == '{') {
        i = w.find('}');
        if (i == std::string::npos) return false;
        ++i;
    } else if (w.size() > 1 && w[0] == '&' && w[1] == '>') {
        i = 1;
    } else {
        while (i < w.size() && w[i] >= '0' && w[i] <= '9') ++i;
    }
    if (i >= w.size() || (w[i] != '<' && w[i] != '>')) return false;
    while (i < w.size() && (w[i] == '<' || w[i] == '>' || w[i] == '|' || w[i] == '&')) ++i;
    alone = i == w.size();
    return true;
}

/** Where the script of a shell's `-c` is in its words from `at` (the shell's name), or npos; `reads_input`: it has none and
 *  no file to run, so it runs what comes on its input (`. /dev/stdin` too). */
size_t shell_script(const std::vector<std::string>& words, size_t at, bool& reads_input) {
    reads_input = false;
    static const char* const kShells[] = {"sh", "bash", "zsh", "dash", "ksh", ".", "source"};
    if (at >= words.size()) return std::string::npos;
    const std::string name = basename_posix(words[at]);
    if (std::none_of(std::begin(kShells), std::end(kShells), [&](const char* s) { return name == s; }))
        return std::string::npos;
    const bool sourced = name == "." || name == "source";
    // The first operand from `k`, past the options, their values and the redirections.
    bool input_asked = false;
    bool only_told = false;  // --version, --help: it runs nothing
    const auto operand = [&](size_t k) {
        for (bool options = true; k < words.size(); ++k) {
            const std::string& w = words[k];
            bool alone = false;
            if (is_redirection(w, alone)) {
                if (alone) ++k;
                continue;
            }
            if (!options || w.empty() || (w[0] != '-' && w[0] != '+')) break;
            if (w == "--" || w == "-") {
                options = false;
                continue;
            }
            only_told = only_told || w == "--version" || w == "--help";
            const bool letters = w.size() > 1 && w[1] != '-';
            if (letters && w[0] == '-' && w.find('s') != std::string::npos) input_asked = true;
            // -o NAME, +o NAME, -eo NAME, -O NAME, --rcfile FILE, --init-file FILE, --emulate MODE
            if ((letters && (w.back() == 'o' || w.back() == 'O')) || w == "--rcfile" || w == "--init-file" || w == "--emulate") ++k;
        }
        return k;
    };
    if (!sourced) {
        // -c alone or in a cluster (`bash -lc`, `zsh -ec`), wherever it stands. The script is the first operand after it.
        for (size_t k = at + 1; k < words.size(); ++k) {
            const std::string& w = words[k];
            if (w == "--") break;
            if (w.size() < 2 || w[0] != '-' || w[1] == '-' || w.find('c') == std::string::npos) continue;
            const size_t script = operand(k);  // from the cluster itself, whose last letter may take a value (-ceuo NAME)
            return script < words.size() ? script : std::string::npos;
        }
    }
    const size_t file = operand(at + 1);
    const bool names_input = file < words.size() && (words[file] == "/dev/stdin" || words[file] == "/dev/fd/0");
    reads_input = !only_told && (names_input || (!sourced && (input_asked || file >= words.size())));
    return std::string::npos;
}

/** Whether a simple command is, wherever its program may start, a shell that runs its input. */
bool runs_its_input(const std::vector<std::string>& words) {
    for (const size_t at : command_starts(words)) {
        bool reads_input = false;
        (void)shell_script(words, at, reads_input);
        if (!reads_input) continue;
        // `command -v bash` looks it up.
        bool looked_up = false;
        for (size_t i = 0; i + 1 < at; ++i)
            looked_up = looked_up || (words[i] == "command" && (words[i + 1] == "-v" || words[i + 1] == "-V"));
        if (!looked_up) return true;
    }
    return false;
}

}  // namespace

std::vector<SimpleCommand> simple_commands(std::string_view line, bool read_comments) {
    std::vector<SimpleCommand> out;
    std::vector<std::string> words;
    std::string word;
    bool in_word = false;
    // Here-documents begun on this line, in the order their bodies come, each with the command it is of.
    struct HereDoc {
        std::string delim;
        bool quoted;
        size_t command;
    };
    std::vector<HereDoc> heredocs;
    struct Body {
        std::string text;
        bool quoted;
        size_t command;
    };
    std::vector<Body> bodies;
    // Open brackets of bash's old arithmetic expansion, $[ ], whose << is a shift too.
    size_t arith_brackets = 0;
    // Open parentheses of an arithmetic expansion or command, $(( )) or (( )), whose << is a shift, not a
    // here-document (0 outside one).
    size_t arith_parens = 0;
    // A comment runs to the end of its line. Its words are still read as commands (an interactive zsh, `zsh -i -c`,
    // starts with comments off, and a backquote may close past a #), but a << in it starts no here-document.
    bool in_comment = false;
    // Of each command: the pipeline it is in and how many pipes are before it there, to know which reads another's output.
    struct Place {
        size_t pipeline;
        size_t pipes;
    };
    std::vector<Place> places;
    size_t pipeline = 0;
    size_t pipes = 0;
    std::optional<size_t> here_string;  // where in the command's words the text of a <<< is
    auto flush = [&]() {
        if (in_word) words.push_back(word);
        word.clear();
        in_word = false;
    };
    auto end = [&]() {
        flush();
        if (here_string.has_value()) {
            if (*here_string < words.size()) {
                bodies.push_back(Body{words[*here_string], false, out.size()});
                words.erase(words.begin() + static_cast<std::ptrdiff_t>(*here_string));
            }
            here_string.reset();
        }
        if (!words.empty()) {
            out.push_back(SimpleCommand{words, {}, {}});
            places.push_back(Place{pipeline, pipes});
        }
        words.clear();
    };
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\n') {
            // What a comment opened is no more open than the comment.
            if (in_comment) arith_brackets = arith_parens = 0;
            in_comment = false;
        }
        if (c == '\n' && !heredocs.empty()) {
            end();
            size_t from = i;
            for (const HereDoc& d : heredocs) {
                size_t body_end = line.size();
                const size_t past = from < line.size() ? heredoc_close(line, from, d.delim, body_end) : std::string_view::npos;
                if (from + 1 < body_end) bodies.push_back(Body{std::string(line.substr(from + 1, body_end - from - 1)), d.quoted, d.command});
                from = past == std::string_view::npos ? line.size() : past - 1;
            }
            i = from;
            heredocs.clear();
            ++pipeline;
            pipes = 0;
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
        } else if (c == '$' && i + 1 < line.size() && line[i + 1] == '[') {
            arith_brackets += 1;
            word += "$[";
            in_word = true;
            ++i;
        } else if (arith_brackets > 0 && (c == '[' || c == ']')) {
            arith_brackets += c == '[' ? 1 : -1;
            word += c;
            in_word = true;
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
            here_string = words.size();
            i += 2;
        } else if (c == '<' && i + 1 < line.size() && line[i + 1] == '<' && arith_parens == 0 && arith_brackets == 0 && !in_comment) {
            flush();
            size_t len = 0;
            std::string delim;
            bool quoted = false;
            if (heredoc_start(line, i, len, delim, quoted)) {
                heredocs.push_back(HereDoc{delim, quoted, out.size()});
                i += len - 1;
            } else {
                ++i;
            }
        } else if (((c == '&' || c == '|') && i > 0 && (line[i - 1] == '>' || (c == '&' && line[i - 1] == '<')) &&
                    !(i > 1 && line[i - 2] == '\\')) ||
                   (c == '&' && i + 1 < line.size() && line[i + 1] == '>')) {
            // 2>&1, <&3, >|f and &>f: part of the redirection, and no end of the command. An escaped or quoted > is a
            // word's own.
            if (c == '&' && i + 1 < line.size() && line[i + 1] == '>' && (i == 0 || line[i - 1] != '>')) flush();
            word += c;
            in_word = true;
        } else if ((c == '>' || c == '<') && in_word && !word.empty() && word != "&" && word.back() != '>' && word.back() != '<' &&
                   word.front() != '{' && !std::all_of(word.begin(), word.end(), [](char d) { return d >= '0' && d <= '9'; })) {
            // A redirection starts a word of its own (codex>/dev/null), but for the descriptor before it.
            flush();
            word += c;
            in_word = true;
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
            const bool doubled = i + 1 < line.size() && line[i + 1] == c;
            if (c == '|' && !doubled) {
                if (i + 1 < line.size() && line[i + 1] == '&') ++i;  // |&, one pipe
                ++pipes;
            } else if (c != '(' && c != ')') {
                if (c == '|') ++i;  // ||
                ++pipeline;
                pipes = 0;
            }
        } else if (c == ' ' || c == '\t') {
            flush();
        } else {
            word += c;
            in_word = true;
        }
    }
    end();
    if (bodies.empty()) return out;
    // What of the bodies a shell runs: the substitutions of one with no quote in its delimiter, and the whole of one that
    // is the input of a shell with no other script, its own or, through a pipe, one after it in its pipeline.
    for (const Body& b : bodies) {
        while (out.size() <= b.command) {
            out.push_back(SimpleCommand{});
            places.push_back(Place{pipeline, pipes});
        }
    }
    constexpr size_t kNone = std::string::npos;
    std::vector<size_t> own(out.size(), kNone);    // k when command k runs its input
    std::vector<size_t> after(out.size(), kNone);  // the next that does, past a pipe
    for (size_t k = out.size(); k-- > 0;) {
        if (runs_its_input(out[k].words)) own[k] = k;
        if (k + 1 >= out.size() || places[k + 1].pipeline != places[k].pipeline) continue;
        after[k] = places[k + 1].pipes != places[k].pipes && own[k + 1] != kNone ? k + 1 : after[k + 1];
    }
    for (Body& b : bodies) {
        if (!b.quoted) {
            for (auto& s : substitutions_in(b.text)) out[b.command].scripts.push_back(std::move(s));
        }
        const size_t reader = own[b.command] != kNone ? own[b.command] : after[b.command];
        if (reader != kNone) out[reader].fed.push_back(SimpleCommand::Fed{std::move(b.text), !b.quoted});
    }
    return out;
}

/** The letters and long options of a prefix that take no value: any other is one this does not know. */
bool prefix_option_takes_none(std::string_view prefix, std::string_view option) {
    struct Flags {
        std::string_view prefix;
        std::string_view letters;
        std::string_view longs;  // space-separated
    };
    static constexpr Flags kFlags[] = {
        {"sudo", "ABbEeHiKklNnPSsVv", "--askpass --background --preserve-env --edit --set-home --login --remove-timestamp "
                                      "--reset-timestamp --list --non-interactive --preserve-groups --stdin --shell --validate"},
        {"env", "0iv", "--ignore-environment --null --debug"},
        {"nice", "0123456789", ""},
        {"xargs", "0eilportx", "--null --no-run-if-empty --verbose --interactive --exit --open-tty --eof --replace --max-lines"},
        {"ionice", "t", "--ignore"},
        {"caffeinate", "dimsu", ""},
        {"exec", "cl", ""},
        {"command", "pvV", ""},
        {"time", "ahlpqvV", "--append --portability --quiet --verbose"},
        {"chronic", "ev", ""},
        {"timeout", "v", "--foreground --preserve-status --verbose"},
        {"gtimeout", "v", "--foreground --preserve-status --verbose"},
    };
    if (option.find('=') != std::string_view::npos || option == "--" || option == "-") return true;
    for (const auto& f : kFlags) {
        if (f.prefix != prefix) continue;
        if (option.size() > 2 && option[1] == '-') {
            for (size_t at = 0; at < f.longs.size();) {
                const size_t sp = std::min(f.longs.find(' ', at), f.longs.size());
                if (f.longs.substr(at, sp - at) == option) return true;
                at = sp + 1;
            }
            return false;
        }
        return std::all_of(option.begin() + 1, option.end(), [&](char ch) { return f.letters.find(ch) != std::string_view::npos; });
    }
    return false;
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
        {"time", "-f -o --format --output"},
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

namespace {

/** Whether an option of a prefix is one this knows: a flag, one with its value in the next word, or in the same. */
bool known_prefix_option(std::string_view prefix, std::string_view option) {
    if (prefix_option_takes_none(prefix, option) || prefix_option_takes_value(prefix, option)) return true;
    if (option.size() < 3 || option[1] == '-') return false;
    // A value in the same word, after flags or none (-n1, -iP, -0n1, -uroot).
    for (size_t j = 1; j < option.size(); ++j) {
        const char name[2] = {'-', option[j]};
        const std::string_view one(name, 2);
        if (prefix_option_takes_value(prefix, one)) return true;
        if (prefix == "xargs" && (option[j] == 'i' || option[j] == 'e' || option[j] == 'l')) return true;
        if (!prefix_option_takes_none(prefix, one)) return false;
    }
    return true;
}

/** command_start from word `i`, inside the options of the prefix `within` when it is not empty. `also`: the word past the
 *  one that an option it does not know may have for its value, and that option's prefix. */
size_t start_from(const std::vector<std::string>& words, size_t i, std::string within,
                  std::vector<std::pair<std::string, std::string>>* assigns, bool* via_xargs,
                  std::vector<std::pair<size_t, std::string>>* also) {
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
    const auto unsure = [&](const std::string& prefix) {
        if (also != nullptr && i + 2 <= words.size() && !known_prefix_option(prefix, words[i])) also->emplace_back(i + 2, prefix);
    };
    while (i < words.size() || !within.empty()) {
        if (i >= words.size()) break;
        const std::string& w = words[i];
        size_t eq = 0;
        if (within.empty() && is_assignment(w, eq)) {
            if (assigns != nullptr) assigns->emplace_back(w.substr(0, eq), w.substr(eq + 1));
            ++i;
            continue;
        }
        const bool resumed = !within.empty();
        const std::string base = resumed ? std::exchange(within, {}) : basename_posix(w);
        // A prefix before a keyword: `time` is both, and `time -p ssh` runs ssh, not -p.
        if (is_prefix(base)) {
            if (base == "xargs" && via_xargs != nullptr) *via_xargs = true;
            if (!resumed) ++i;
            // env and sudo set any NAME=value, a shell's name or not (a.b=1), and sudo takes options after one too.
            const bool sets = base == "env" || base == "sudo";
            while (i < words.size()) {
                if (!words[i].empty() && words[i][0] == '-') {
                    unsure(base);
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
            if (!resumed) ++i;
            while (i < words.size() && words[i].size() > 0 && words[i][0] == '-') {
                unsure(base);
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

}  // namespace

size_t command_start(const std::vector<std::string>& words, std::vector<std::pair<std::string, std::string>>* assigns,
                     bool* via_xargs) {
    return start_from(words, 0, {}, assigns, via_xargs, nullptr);
}

std::vector<size_t> command_starts(const std::vector<std::string>& words) {
    std::vector<std::pair<size_t, std::string>> todo;
    std::vector<size_t> out{start_from(words, 0, {}, nullptr, nullptr, &todo)};
    // Each place is looked at once, so however many options are unknown the work is the words' own.
    for (size_t k = 0; k < todo.size(); ++k) {
        const auto next = todo[k];
        if (std::find(todo.begin(), todo.begin() + static_cast<std::ptrdiff_t>(k), next) != todo.begin() + static_cast<std::ptrdiff_t>(k)) continue;
        if (todo.size() > 256) throw std::length_error("prefix options");
        const size_t at = start_from(words, next.first, next.second, nullptr, nullptr, &todo);
        if (at < words.size() && std::find(out.begin(), out.end(), at) == out.end()) out.push_back(at);
    }
    return out;
}

std::vector<std::string> without_redirections(const std::vector<std::string>& words) {
    std::vector<std::string> out;
    for (size_t i = 0; i < words.size(); ++i) {
        bool alone = false;
        if (!is_redirection(words[i], alone)) out.push_back(words[i]);
        else if (alone) ++i;
    }
    return out;
}

std::string quoted_line(const std::vector<std::string>& words, size_t from) {
    std::string out;
    for (size_t i = from; i < words.size(); ++i) {
        out += out.empty() ? "'" : " '";
        for (const char ch : words[i]) {
            if (ch == '\'') out += "'\\''";
            else out += ch;
        }
        out += "'";
    }
    return out;
}

std::optional<std::string> script_in_words(const std::vector<std::string>& words, size_t at) {
    bool reads_input = false;
    if (const size_t script = shell_script(words, at, reads_input); script != std::string::npos) return words[script];
    if (at >= words.size() || basename_posix(words[at]) != "eval") return std::nullopt;
    std::string joined;
    for (size_t i = at + 1; i < words.size(); ++i) {
        if (i == at + 1 && words[i] == "--") continue;
        joined += (joined.empty() ? "" : " ") + words[i];
    }
    return joined;
}

std::optional<std::string> env_split_line(const std::vector<std::string>& words, size_t upto) {
    for (size_t e = 0; e < std::min(upto, words.size()); ++e) {
        if (basename_posix(words[e]) != "env") continue;
        for (size_t i = e + 1; i < words.size() && !words[i].empty() && words[i][0] == '-'; ++i) {
            const std::string& w = words[i];
            std::string text;
            size_t rest = i + 1;
            const size_t s = w.size() > 1 && w[1] != '-' ? w.find('S') : std::string::npos;
            if (w.compare(0, 15, "--split-string=") == 0) {
                text = w.substr(15);
            } else if (w == "--split-string" || (s != std::string::npos && s + 1 == w.size())) {
                if (rest < words.size()) text = words[rest++];
            } else if (s != std::string::npos) {
                text = w.substr(s + 1);
            } else {
                if (prefix_option_takes_value("env", w)) ++i;
                continue;
            }
            const std::string after = quoted_line(words, rest);
            return "env " + text + (after.empty() ? "" : " " + after);
        }
    }
    return std::nullopt;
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
