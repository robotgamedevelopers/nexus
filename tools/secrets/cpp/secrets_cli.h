#pragma once

#include <functional>
#include <istream>
#include <map>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "nexus/vault/types.h"

namespace nexus::tools::secrets {

inline constexpr int kExitOk = 0;
inline constexpr int kExitRefused = 2;
inline constexpr int kExitExecRefused = 125;
inline constexpr std::size_t kMaxSecretValueBytes = 65536;

// Environment variables that carry vault/key configuration and must never reach child processes
// or be stored/injected as secret names.
const std::vector<std::string>& identity_env_blocklist();
bool is_blocked_identity_env(std::string_view name);
bool is_valid_env_name(std::string_view name);
bool has_path_traversal(std::string_view path);

struct ExecInvocation {
    std::vector<std::string> argv;
    std::map<std::string, std::string> child_env;  // ambient minus identityEnv plus --only secrets
    std::string cwd;
};

struct ExecOutcome {
    int exit_code = 0;
    std::string captured_stdout;
    std::string captured_stderr;
};

using ExecRunner = std::function<ExecOutcome(const ExecInvocation&)>;

struct CliContext {
    std::istream* in = nullptr;
    std::ostream* out = nullptr;
    std::ostream* err = nullptr;
    std::map<std::string, std::string> env;
    ExecRunner exec_runner;  // injectable for deterministic unit tests
};

// Runs the standalone C++17 nexus-secrets CLI (zero Go, backed by app/vault PQ VaultStore).
int run_cli(const std::vector<std::string>& args, CliContext& ctx);

// Builds a clean child environment by stripping all identityEnv variables from ambient_env
// and adding only the requested secret values.
std::map<std::string, std::string> build_clean_child_env(
    const std::map<std::string, std::string>& ambient_env,
    const std::vector<std::pair<std::string, nexus::app::vault::SecretBytes>>& injected);

// Returns full usage text or per-verb help text.
std::string usage_text(std::string_view verb = {});

}  // namespace nexus::tools::secrets
