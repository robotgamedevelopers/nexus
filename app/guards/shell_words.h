// The words of a shell line, as v1.0.80's guards read them (drivers/claude/src/roots.ts simpleCommands, landing).
//
// The admin AI's two guards (ssh_identity.h, nexus_kill.h) read the text of a shell command before it runs. They read
// text, as v1 does: what a script file or a here-document runs is not seen. This is v1's tokenizer, kept exactly,
// quirks included (a `$(` splits a word at the parenthesis, as v1's does), because the guards' cases were written
// against it.
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::guards {

/** One simple command's words, unquoted. */
struct SimpleCommand {
    std::vector<std::string> words;
};

/**
 * The simple commands of a shell line, words unquoted: split on ; & | ( ) and newlines, quotes kept together, a
 * here-document's body dropped (it is data, not a command). v1: roots.ts simpleCommands.
 */
std::vector<SimpleCommand> simple_commands(std::string_view line);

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
 * Whether `option` of the prefix command `prefix` (sudo, env, nice, xargs, ...) takes the next word as its value, so
 * that word is not the command it runs: `sudo -u nova pkill ...` runs pkill, `sudo -s pkill ...` too (-s takes none).
 */
bool prefix_option_takes_value(std::string_view prefix, std::string_view option);

/** Where a path spelling lands from `cwd`: ~ and $HOME expanded, `..` taken, the firmlink folded, a link resolved. */
std::string landing(const std::string& raw, const std::string& cwd, const std::string& home, const RealPath& realpath);

}  // namespace nexus::guards
