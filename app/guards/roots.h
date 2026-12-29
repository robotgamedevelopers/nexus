// The root rule for the commands nexus runs for an AI itself (docs/policy.md, "No command acts on a root"): v1.0.80's
// drivers/rpc/nexus_rpc/roots.py, which project_shell asks before a command runs. No command acts on the root
// directory, the home directory, /Users, /Volumes, /Library, /System or a directory above the AI's own; mdfind is
// refused anywhere. The wall is what keeps such a command from a private folder; this refuses it before it runs, with
// the reason. The admin AI, which has no wall, is held to it too.
//
// It is v1's reading word for word, not app/wall's check_command_line: that one has rules of the wall's own (every
// protected directory) and reads an awk program as a path. tests/wall/root-commands.txt is the corpus every port of
// the rule answers (tests/roots_test.cpp).
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "shell_words.h"

namespace nexus::guards {

/** The rule's words, as every refusal begins. */
extern const std::string_view kRootRule;

/** The words of each simple command in a shell line: quotes kept together, a here-document's body dropped. */
std::vector<std::vector<std::string>> root_rule_commands(std::string_view line);

/** Why the rule refuses a shell line run in `cwd` by the AI whose directory is `ai_dir`, or nothing. It asks `realpath`
 *  for each word that could be a path, so with the disk's own it is called off the engine's loop. `stop` ends a long
 *  line's reading: it is refused. */
std::optional<std::string> root_refusal(std::string_view line, const std::string& cwd, const std::string& ai_dir,
                                        const std::string& home, const RealPath& realpath,
                                        const std::function<bool()>& stop = {});

}  // namespace nexus::guards
