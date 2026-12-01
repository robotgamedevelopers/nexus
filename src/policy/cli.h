// `nexus policy <verb> ...`: the Starlark engine's command line, a mode of the one program (src/launch_mode.h,
// docs/builds.md "One program"). The engine is the Rust crate policy/native, linked in as a static library; its
// command line runs in this process through a small C ABI (nexus_policy_cli_v1, policy/native/src/cli.rs). The name
// nexus-policy, a link to the program, runs it too, so the scripts and deploys that call nexus-policy keep working.
//
//   nexus policy preview client|server RULES EVENT <context.json   the fork's answer to one event, as JSON
//   nexus policy apply client|server RULES [HOST-DIR]              write RULES as HOST-DIR/policy.bundle.json
//                                                                   (HOST-DIR defaults to ~/.nexus/<side>)

#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace nexus::policy {

struct CliResult {
    int status = 1;    // the exit status: 0 or 1
    std::string out;   // on 0, the line to print (no newline)
    std::string err;   // on 1, why (no prefix, no newline)
};

// Whether `args` (the verb first) reads stdin: a preview alone.
bool cliReadsInput(const std::vector<std::string>& args);
// The most stdin a preview needs: one byte past the engine's limit, so one too large is refused, never cut short.
std::size_t cliInputLimit();
// One run in this process: `args` without the program's name (the verb first), `input` stdin's bytes, `home` the home
// directory or null. Reads no environment and no stream: the unit tests call it on files in their own directory.
CliResult runCli(const std::vector<std::string>& args, const std::string& input, const char* home);

// main() of the mode: argv[0] the program (`nexus` after the policy word is dropped, or nexus-policy), the verb after
// it. Reads stdin for a preview and HOME (USERPROFILE on Windows), prints the line or `nexus policy: <why>`.
int cliMain(int argc, char** argv);

} // namespace nexus::policy
