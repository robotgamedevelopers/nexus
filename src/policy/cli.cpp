// See cli.h.

#include "policy/cli.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <memory>

extern "C" {
std::size_t nexus_policy_input_limit_v1();
int32_t nexus_policy_cli_v1(std::size_t argc, const char* const* argv, const std::uint8_t* input,
    std::size_t inputLen, const char* home, char** out, char** err);
void nexus_star_free_v1(char*);
}

namespace nexus::policy {
namespace {
std::string take(char* text) {
    std::unique_ptr<char, decltype(&nexus_star_free_v1)> owned(text, nexus_star_free_v1);
    return text ? std::string(text) : std::string();
}
} // namespace

bool cliReadsInput(const std::vector<std::string>& args) { return !args.empty() && args[0] == "preview"; }

std::size_t cliInputLimit() { return nexus_policy_input_limit_v1(); }

CliResult runCli(const std::vector<std::string>& args, const std::string& input, const char* home) {
    std::vector<const char*> argv;
    argv.reserve(args.size());
    for (const auto& a : args) argv.push_back(a.c_str());
    char* out = nullptr;
    char* err = nullptr;
    CliResult r;
    r.status = nexus_policy_cli_v1(argv.size(), argv.data(), reinterpret_cast<const std::uint8_t*>(input.data()),
        input.size(), home, &out, &err);
    r.out = take(out);
    r.err = take(err);
    return r;
}

int cliMain(int argc, char** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i] ? argv[i] : "");
    std::string input;
    if (cliReadsInput(args)) {
        const std::size_t limit = cliInputLimit();
        char buffer[65536];
        while (input.size() < limit) {
            const std::size_t want = std::min(sizeof buffer, limit - input.size());
            const std::size_t got = std::fread(buffer, 1, want, stdin);
            input.append(buffer, got);
            if (got < want) {
                if (std::ferror(stdin)) {
                    std::fprintf(stderr, "nexus policy: reading the context from stdin failed\n");
                    return 1;
                }
                break;
            }
        }
    }
#if defined(_WIN32)
    const char* home = std::getenv("USERPROFILE");
#else
    const char* home = std::getenv("HOME");
#endif
    if (home != nullptr && *home == '\0') home = nullptr;
    const CliResult r = runCli(args, input, home);
    if (r.status == 0) {
        std::printf("%s\n", r.out.c_str());
        return std::fflush(stdout) == 0 ? 0 : 1;
    }
    std::fprintf(stderr, "nexus policy: %s\n", r.err.c_str());
    return r.status;
}

} // namespace nexus::policy
