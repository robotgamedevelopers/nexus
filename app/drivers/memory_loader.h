#pragma once

#include "status.h"
#include "wall_spec.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::drivers {

inline constexpr std::size_t kMaxStartupContextBytes = 256u * 1024u;
inline constexpr std::size_t kMaxMemoryMdBytes = 64u * 1024u;

struct GitExecResult {
    int exit_status = -1;
    std::string stdout_bytes;
    std::string stderr_bytes;
};

using GitRunner = std::function<Status(const std::string& repo_dir, const std::vector<std::string>& git_args,
                                       GitExecResult& out)>;
using RealpathFn = std::function<Status(const std::string& path, std::string& real_out)>;

struct CommittedInstructionsRequest {
    std::string ai_name;
    std::string harness;
    std::string model;
    std::string pronouns;
    std::string note;
    std::string home_repo_dir;
    std::string prefix;
    std::vector<std::string> files;
    // The registry row's definition as v1 writes it (json.dumps, its keys as the row has them:
    // registry_definition.h); empty: written from the fields above.
    std::string definition_json;
};

// A string as Python's json.dumps(..., ensure_ascii=False) writes it.
std::string python_json_string(std::string_view v);

struct CommittedInstructionsResult {
    std::string commit_sha; // strictly from git rev-parse --verify HEAD^{commit}
    std::string real_home_dir;
    std::string prompt_text;
    std::string sha256_hex;
};

// Default POSIX git runner (fork/execvp, zero shell).
Status run_git_direct(const std::string& repo_dir, const std::vector<std::string>& git_args, GitExecResult& out);
Status posix_realpath(const std::string& path, std::string& real_out);

// Loads standing instructions strictly from committed git objects at HEAD^{commit}, NEVER dirty working tree files.
Status read_committed_instructions(const CommittedInstructionsRequest& req, CommittedInstructionsResult& out,
                                   const GitRunner& git = nullptr, const RealpathFn& realpath_fn = nullptr);

// An AI's memory as the server, which has no wall, opens it. What the AI can write it can replace with a link at any
// moment: the path is taken a part at a time, each held open, and from the first directory on it that is one of `written`
// (every directory the AI's sessions write, known by what it is, whatever its spelling) no link is followed; nor is one
// ever in the last place. `fd` is the directory itself, so what was checked is what is read (the caller closes it; -1 on
// Windows, where no AI is walled yet). `inside`: it is in one of `written`.
struct OwnMemory {
    int fd = -1;
    bool inside = false;
};
Status open_own_memory(const std::vector<std::string>& written, const std::string& memory_dir, OwnMemory& out);

// memory.py open_memory_dir, at each start: `memory_dir` checked (validate_memory_dir), made owner only when it is
// nexus's own place for it (under <server_home>/.nexus, the one place there it may be) and is not there, and refused when
// it is any other that is not there, is not a directory or belongs to another user.
Status open_memory_dir(const std::string& memory_dir, const std::string& server_home,
                       const std::vector<std::string>& keep_out);

// Reads `<memory_dir>/MEMORY.md` safely after validating memory_dir containment and opening non-following (`O_NOFOLLOW`).
// Absent MEMORY.md returns Status::ok() with empty `content_out`.
Status read_memory_markdown(std::string_view memory_dir, std::string_view server_home,
                            const std::vector<std::string>& keep_out, std::string& content_out,
                            std::size_t max_bytes = kMaxMemoryMdBytes);

// Composes final AI startup context with harness-specific tool & bus instructions + MEMORY.md section. A Grok AI is told of
// nexus_child_batch only with `child_batches`: when its endpoint serves the tool; and of nexus-worker-<effort> only with
// `grok_efforts`, the levels its account offers, which its start has written as worker types (write_start_room).
// A Muse AI is told of the typed models and efforts only with `child_models`, the account's catalog, as the room's
// staged definitions are written from it (muse_subagent_instructions).
std::string compose_startup_context(Harness harness, std::string_view committed_prompt,
                                    std::string_view memory_markdown, std::string_view project_dir,
                                    bool include_project_tools, bool native_bus_sender, bool child_batches,
                                    const std::vector<std::string>& grok_efforts = {},
                                    const std::optional<std::vector<MuseChildModel>>& child_models = std::nullopt);

} // namespace nexus::app::drivers
