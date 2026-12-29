// The words of a shell line, as v1.0.80's guards read them (drivers/claude/src/roots.ts simpleCommands, landing).
//
// The admin AI's two guards (ssh_identity.h, nexus_kill.h) read the text of a shell command before it runs. They read
// text, as v1 does. This is v1's tokenizer (a `$(` splits a word at the parenthesis, as v1's does), reading escapes,
// here-documents and comments as the shells do.
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::guards {

/** One simple command's words, unquoted, and the text of its here-documents and here-strings that a shell runs. */
struct SimpleCommand {
    std::vector<std::string> words;
    /** Lines in themselves, run by the line's own shell: the command substitutions of a here-document's body whose
     *  delimiter has no quote. */
    std::vector<std::string> scripts;
    /** The scripts this command, a shell with no other, reads from its input: a here-document's whole body or a
     *  here-string, its own or that of the pipeline before it (`bash <<EOF`, `cat <<EOF | sh`). */
    struct Fed {
        std::string text;
        bool expanded;  // by the line's own shell first: its variables are in it
    };
    std::vector<Fed> fed;
};

/**
 * The simple commands of a shell line, words unquoted: split on ; & | ( ) and newlines, quotes kept together, a
 * here-document's body not among them (it is data, but for what SimpleCommand::scripts holds). v1: roots.ts
 * simpleCommands.
 *
 * `read_comments`: a comment's words are read as commands (true: an interactive zsh has comments off, and a backquote
 * may close past a #), or dropped to the end of their line (false: as bash runs them). A guard reads a line both ways
 * and refuses it if either refuses, so neither reading can hide a command or set a variable the other does not.
 */
std::vector<SimpleCommand> simple_commands(std::string_view line, bool read_comments = true);

/** The line with each comment taken out to the end of its line, quotes and backslashes respected (as bash reads it). */
std::string without_comments(std::string_view line);

/** A shell keyword that runs the next word: do then else elif if while until ! { } time. */
bool is_keyword(const std::string& w);

/**
 * Where a simple command's program is: the index of its first word past environment assignments (`X=1`), keywords
 * (`if`, `do`, `!`, `{`), `function NAME`, `coproc [NAME {]` and the prefixes that run the next word (sudo, env, nice,
 * nohup, command, exec, builtin, noglob, nocorrect, time, xargs, caffeinate, stdbuf, ionice, chronic, timeout), each
 * prefix's options skipped with their values. The ssh guard and the kill guard both read a command through it.
 * `assigns` gets each assignment; `via_xargs` is set when one of the prefixes is xargs, whose input adds to the words.
 */
size_t command_start(const std::vector<std::string>& words,
                     std::vector<std::pair<std::string, std::string>>* assigns = nullptr, bool* via_xargs = nullptr);

/**
 * Every place a simple command's program may start: command_start's, first, and, where a prefix has an option this does
 * not know (so that the next word may be its value or the program), the place past that word too. A guard judges each.
 */
std::vector<size_t> command_starts(const std::vector<std::string>& words);

/** The line a program runs that is text in its words: the script of `sh -c SCRIPT`, and eval's words. `at`: where the
 *  program starts. */
std::optional<std::string> script_in_words(const std::vector<std::string>& words, size_t at);

/** What the first `env -S TEXT` before word `upto` splits into words, with the words after it, as a line. A second one is
 *  among those words. */
std::optional<std::string> env_split_line(const std::vector<std::string>& words, size_t upto);

/** The words without their redirections and those's targets (`2>/dev/null`, `> f`, `&>f`). */
std::vector<std::string> without_redirections(const std::vector<std::string>& words);

/** The words as a line that reads back as them. */
std::string quoted_line(const std::vector<std::string>& words, size_t from);

/** Where a path resolves on disk, or nothing when it is not on disk (v1's realpath throwing). */
using RealPath = std::function<std::optional<std::string>(const std::string&)>;

/** The identity: every path is where it is spelled. */
RealPath spelled_realpath();

/** posix.resolve(cwd, p) for an absolute cwd: `.` and `..` taken, doubled and trailing slashes dropped. */
std::string resolve_posix(const std::string& cwd, const std::string& p);

/** posix.basename. */
std::string basename_posix(std::string_view p);

/**
 * How deep a line nests commands (substitutions, `sh -c`, eval, ProxyCommand) before a guard stops reading it and
 * refuses it whole. v1 has the same end: past its stack, JavaScript threw and the call was refused ("could not check").
 */
inline constexpr int kMaxNestingDepth = 64;
/**
 * How much text inside a line's text a guard reads in all, each line counted whole at every level it is in. The judge
 * runs in the server every AI shares: past either bound the line is refused as one nested too deep. v1 has no such bound;
 * its guard ran in the AI's own driver.
 */
struct Nesting {
    static constexpr int kMaxLines = 2000;
    static constexpr size_t kMaxBytes = 8u * 1024u * 1024u;
    int lines = 0;
    size_t bytes = 0;
    bool take(size_t size) {
        ++lines;
        bytes += size;
        return lines <= kMaxLines && bytes <= kMaxBytes;
    }
};

/**
 * Whether `option` of the prefix command `prefix` (sudo, env, nice, xargs, ...) takes the next word as its value, so
 * that word is not the command it runs: `sudo -u nova pkill ...` runs pkill, `sudo -s pkill ...` too (-s takes none).
 */
bool prefix_option_takes_value(std::string_view prefix, std::string_view option);

/** Where a path spelling lands from `cwd`: ~ and $HOME expanded, `..` taken, the firmlink folded, a link resolved. */
std::string landing(const std::string& raw, const std::string& cwd, const std::string& home, const RealPath& realpath);

}  // namespace nexus::guards
