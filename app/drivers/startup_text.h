// Row 1.16 (t-sp-instructions), part 2: an AI's standing instructions and memory index, composed and handed to its
// harness as v1.0.80 does.
//
// v1 composes the text in two places and hands it over once per conversation:
//   1. The launcher (policy/nexus_policy.py, ai-driver): the AI's committed startup definition (prefix, home line,
//      registry row, home files at HEAD^{commit}; ai_identity.resolve, which v2's read_committed_instructions ports),
//      with the project's AGENTS.md block after it (project_agents, :956), given on --startup-context-fd.
//      v1 then adds its table of nova-* commands and the tools that replace them (policy/nova_steer.py): tool_table.
//      Its stand-ins on the AI's PATH are not in v2, and so neither is its sentence on them.
//   2. The rpc driver (Codex, Grok, Antigravity, Muse) adds the AI's memory and its index, MEMORY.md
//      (drivers/rpc/nexus_rpc/ai_dirs.py memory_text; driver.py:1649-1652). Claude reads its index itself, from the
//      auto-memory directory it is given (drivers/claude/src/memory.ts withMemory), so Claude's text has none.
// How each harness takes it (tests/driver/agents_md_cases.json; drivers/rpc/nexus_rpc/backends.py):
//   Claude       the system prompt's append, on every query (v2: initialize's appendSystemPrompt)
//   Codex        thread/start and thread/resume developerInstructions (backends.py:1756)
//   Antigravity  session/new and session/load _meta.antigravity.systemPrompt.append (backends.py:2184-2186)
//   Grok         an embedded resource, nexus://ai/startup, first in the first prompt of a conversation the driver
//                began; never on a resumed one, which has it already (backends.py:593-607, 2678-2689)
//   Muse         a text part, the instructions and a blank line, first in the first prompt of a conversation the
//                driver began (backends.py:3007)
#pragma once

#include "status.h"

#include <cstddef>
#include <string>
#include <set>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

// ai_dirs.py: the memory's index and the most of it the startup text carries.
inline constexpr std::string_view kMemoryIndex = "MEMORY.md";
inline constexpr std::size_t kMemoryIndexCap = 16u * 1024u;
// nexus_policy.py:35-40: the AGENTS.md block's marks and limits.
inline constexpr std::string_view kProjectAgentsBegin = "<<< nexus: the project's AGENTS.md >>>";
inline constexpr std::string_view kProjectAgentsEnd = "<<< nexus: end of the project's AGENTS.md >>>";
inline constexpr std::size_t kMaxProjectAgents = 128u * 1024u;
inline constexpr std::size_t kMaxStartupContext = 256u * 1024u;
inline constexpr std::size_t kStartupMargin = 8u * 1024u;

// ai_dirs.py memory_text, byte for byte: where the AI's memory is, how it reaches it (`reachable`: a tool of its own
// writes it this conversation), and its index at most `cap` bytes, cut at a line's end. The index is opened once,
// never through a link, and only as a regular file.
// `dir_fd`: the directory, already open (open_own_memory), read in place of opening it by its path; -1 for none.
std::string memory_text(const std::string& directory, bool reachable, std::size_t cap = kMemoryIndexCap,
                        int dir_fd = -1);

// nexus_policy.py project_agents, byte for byte: the block giving the AI its project directory's AGENTS.md, or "" when
// there is none. Opened where it is, never through a link, a regular file with one link; one that cannot be given whole
// (past kMaxProjectAgents or the `room` left in the context) is named, never cut.
std::string project_agents_block(const std::string& project, std::size_t room);

// The launcher's text (1. above): the committed definition (empty when the AI has none) with the project's AGENTS.md
// block after it, its room what the committed text leaves of kMaxStartupContext less kStartupMargin. With no committed
// text, the block's leading blank lines are dropped.
std::string launcher_startup_text(std::string_view committed, const std::string& project_dir);

// v1's table of the nova-* commands and the nexus tool that does the work of each (policy/nova_steer.py STEER and
// instructions), with a row only for a tool in `served`; "" with none.
std::string tool_table(const std::set<std::string>& served);

// v1's words for every conversation, whatever the harness, byte for byte (drivers/rpc/nexus_rpc/ai-setup.txt and
// file-access-rule.txt, stripped; driver.py:2747-2751, driver.ts:1322-1330).
extern const std::string_view kAiSetupGuide;
extern const std::string_view kFileAccessRule;
// driver.py extra_dirs_line: the directories beyond its own the AI may read, or "" with none. (v1's line also names
// writable ones, which v2's session configuration does not have.)
std::string extra_dirs_line(const std::vector<std::string>& read_dirs);

// Whether `in` decodes as strict UTF-8, as Python's bytes.decode("utf-8") takes it.
bool valid_utf8(std::string_view in);

// What every AI is told of its children's model and effort (drivers/rpc/nexus_rpc/child-choice.txt).
extern const std::string_view kChildChoice;
// The same with how Claude and Codex do it (startup-text.ts kClaudeChildLine, driver.py codex_child_line); "" for the
// others, whose own sub-agent lines carry it (compose_startup_context, muse_subagent_instructions).
std::string child_choice_line(Harness harness);

// ai_dirs.py place_text for a harness that starts in the AI's work directory itself, as every one does in v2: v1's
// second sentence, on the private room a harness starts in, is given only when it starts in one.
std::string place_text(const std::string& work_dir);

// Whether the harness's AI works through the nexus_project project_shell tool (v1 project_tools.PROJECT_HARNESSES):
// Claude and Codex have shells of their own and are never told of it.
inline bool uses_project_shell(Harness harness) {
    return harness == Harness::Grok || harness == Harness::Antigravity || harness == Harness::Muse;
}

// Room harnesses use the seat's tools for project work even when their caller is the admin.
inline bool requires_engine_wall(Harness harness, bool admin) {
    return harness != Harness::Mock && (!admin || uses_project_shell(harness));
}

// Whether the AI's memory text says a tool of its own writes the memory (driver.py:1652): the admin's, Codex's (its
// profile grants it), and any harness with the project shell.
inline bool memory_reachable(Harness harness, bool admin, bool include_project_tools) {
    return admin || harness == Harness::Codex || (uses_project_shell(harness) && include_project_tools);
}

// Handing the text over (see the table above). Each takes the harness's encoded JSON-RPC line and returns it with
// the instructions put where v1 puts them; a line it does not change, or an empty `instructions`, is returned as is.
std::string with_session_open_instructions(Harness harness, const std::string& line, std::string_view instructions);
std::string with_first_prompt_instructions(Harness harness, const std::string& line, std::string_view instructions);
// Whether `harness` takes the instructions with the first prompt of a conversation the driver began (Grok, Muse).
inline bool instructions_ride_first_prompt(Harness harness) {
    return harness == Harness::Grok || harness == Harness::Muse;
}

} // namespace nexus::app::drivers
