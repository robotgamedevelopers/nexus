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
};

struct CommittedInstructionsResult {
    std::string commit_sha; // strictly from git rev-parse --verify HEAD^{commit}
    std::string real_home_dir;
    std::string prompt_text;
    std::string sha256_hex;
};

// Builds hardened git argv with repo-config execution neutralised (--no-optional-locks,
// protocol.allow=never, protocol.ext.allow=never, core.fsmonitor=false, core.hooksPath=null, etc.).
std::vector<std::string> build_hardened_git_argv(std::string_view git_bin, std::string_view repo_dir,
                                                 const std::vector<std::string>& git_args,
                                                 bool is_windows = false);

// Builds minimal scrubbed environment for read-only git inspection (GIT_NO_LAZY_FETCH=1,
// GIT_ALLOW_PROTOCOL=, GIT_CONFIG_NOSYSTEM=1, GIT_CONFIG_GLOBAL=null, etc.).
std::vector<std::string> build_hardened_git_env(bool is_windows = false);

// Hardened direct git runner (absolute git binary via execve with scrubbed env, concurrent
// stdout/stderr polling, and disabled promisor lazy-fetch / protocol / fsmonitor / hooks).
Status run_git_direct(const std::string& repo_dir, const std::vector<std::string>& git_args, GitExecResult& out);
Status posix_realpath(const std::string& path, std::string& real_out);

// Loads standing instructions strictly from committed git objects at HEAD^{commit}, NEVER dirty working tree files.
Status read_committed_instructions(const CommittedInstructionsRequest& req, CommittedInstructionsResult& out,
                                   const GitRunner& git = nullptr, const RealpathFn& realpath_fn = nullptr);

// Reads `<memory_dir>/MEMORY.md` safely after validating memory_dir containment and opening non-following (`O_NOFOLLOW`).
// Absent MEMORY.md returns Status::ok() with empty `content_out`.
Status read_memory_markdown(std::string_view memory_dir, std::string_view server_home,
                            const std::vector<std::string>& keep_out, std::string& content_out,
                            std::size_t max_bytes = kMaxMemoryMdBytes);

// Composes final AI startup context with harness-specific tool & bus instructions + MEMORY.md section.
std::string compose_startup_context(Harness harness, std::string_view committed_prompt,
                                    std::string_view memory_markdown, std::string_view project_dir,
                                    bool include_project_tools, bool native_bus_sender);

} // namespace nexus::app::drivers
