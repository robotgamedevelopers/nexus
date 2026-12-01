// Unit tests of the engine's command line through its C ABI (nexus_policy_cli_v1, src/policy/cli.h), in this process:
// `nexus policy preview` and `nexus policy apply` on the shipped rules and on rules written here, every refusal, and
// the raw ABI's null arguments. No time, no socket, no network, no environment: the home directory is an argument, and
// every file is under the test's working directory.
//
//   policy_cli_test RULES     RULES is the repository's policy/rules

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "policy/cli.h"
#include "policy/stale.h"

extern "C" {
std::size_t nexus_policy_input_limit_v1();
int32_t nexus_policy_cli_v1(std::size_t argc, const char* const* argv, const std::uint8_t* input,
    std::size_t inputLen, const char* home, char** out, char** err);
void nexus_star_free_v1(char*);
}

namespace {

namespace fs = std::filesystem;
using nexus::policy::CliResult;
using nexus::policy::runCli;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

void write(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

// A refusal: status 1, nothing to print, and why says `part`.
bool refused(const CliResult& r, const std::string& part) {
    if (r.status == 1 && r.out.empty() && contains(r.err, part)) return true;
    std::fprintf(stderr, "  expected a refusal saying \"%s\"; status %d, out \"%s\", err \"%s\"\n", part.c_str(),
        r.status, r.out.c_str(), r.err.c_str());
    return false;
}

bool answered(const CliResult& r, const std::string& line) {
    if (r.status == 0 && r.err.empty() && r.out == line) return true;
    std::fprintf(stderr, "  expected \"%s\"; status %d, out \"%s\", err \"%s\"\n", line.c_str(), r.status,
        r.out.c_str(), r.err.c_str());
    return false;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: policy_cli_test RULES\n");
        return 2;
    }
    const std::string rules = argv[1];
    const fs::path work = fs::current_path() / "run";
    fs::remove_all(work);
    fs::create_directories(work);

    // The usage, and which verb reads stdin.
    CHECK(refused(runCli({}, "", nullptr), "usage: nexus policy preview"));
    CHECK(refused(runCli({"show", "client", rules}, "", nullptr), "usage:"));
    CHECK(refused(runCli({"apply", "client"}, "", nullptr), "usage:"));
    CHECK(refused(runCli({"preview", "client", rules}, "", nullptr), "usage:"));
    CHECK(refused(runCli({"apply", "client", rules, "a", "b"}, "", nullptr), "usage:"));
    CHECK(refused(runCli({"apply", "window", rules}, "", nullptr), "side must be client or server"));
    CHECK(nexus::policy::cliReadsInput({"preview", "client"}) && !nexus::policy::cliReadsInput({"apply"}) &&
        !nexus::policy::cliReadsInput({}));
    CHECK(nexus::policy::cliInputLimit() == 2u * 1024 * 1024 + 1 && nexus_policy_input_limit_v1() == 2u * 1024 * 1024 + 1);

    // Preview: the shipped choices, as docs/policy.md shows them.
    CHECK(answered(runCli({"preview", "client", rules, "text_zoom"}, R"({"current":0,"delta":1,"min":-3,"max":4})",
        nullptr), "1"));
    CHECK(answered(runCli({"preview", "server", rules, "account_after_limit"},
        R"({"current":"one","linked":["one","two"],"eligible":["two"]})", nullptr), "\"two\""));
    // ... and its refusals: a context that is not JSON, not an object, or one byte past the limit.
    CHECK(refused(runCli({"preview", "client", rules, "text_zoom"}, "not json", nullptr), "expected"));
    CHECK(refused(runCli({"preview", "client", rules, "text_zoom"}, "[1]", nullptr), "context must be a JSON object"));
    CHECK(refused(runCli({"preview", "client", rules, "text_zoom"}, std::string(nexus::policy::cliInputLimit(), ' '),
        nullptr), "context too large"));

    // Rules of the test's own: a client that loads a module, and one that loads the server's side.
    const fs::path own = work / "own";
    write(own / "config.json", R"({"step": 7})");
    write(own / "client.star", "load(\"lib/step.star\", \"step\")\n"
        "def decide(event, context, config):\n    return step(config)\n");
    write(own / "lib/step.star", "def step(config):\n    return config[\"step\"]\n");
    CHECK(answered(runCli({"preview", "client", own.string(), "anything"}, "{}", nullptr), "7"));
    write(own / "server.star", "def decide(event, context, config):\n    return 1\n");
    write(own / "bad/client.star", "load(\"server.star\", \"decide\")\n");
    write(own / "bad/config.json", "{}");
    CHECK(refused(runCli({"preview", "client", (own / "bad").string(), "x"}, "{}", nullptr), "client cannot import server.star"));
    write(own / "escape/client.star", "load(\"../client.star\", \"decide\")\n");
    write(own / "escape/config.json", "{}");
    CHECK(refused(runCli({"apply", "client", (own / "escape").string(), work.string()}, "", nullptr),
        "invalid module name ../client.star"));
    write(own / "syntax/client.star", "def decide(:\n");
    write(own / "syntax/config.json", "{}");
    CHECK(refused(runCli({"apply", "client", (own / "syntax").string(), work.string()}, "", nullptr), "client.star"));
    CHECK(refused(runCli({"apply", "client", (work / "absent").string(), work.string()}, "", nullptr), "opening"));

    // Apply to a host directory given: the bundle is the one this build packages (nothing stale), and nothing else is
    // left in the directory (the temporary file was renamed into place).
    const fs::path client = work / "host-client";
    fs::create_directories(client);
    const fs::path bundle = client / "policy.bundle.json";
    CHECK(answered(runCli({"apply", "client", rules, client.string()}, "", nullptr),
        "Applied client policy to " + bundle.string()));
    CHECK(fs::is_regular_file(bundle) && nexus::policy::staleBundle("client", bundle.string()).empty());
    CHECK(std::distance(fs::directory_iterator(client), fs::directory_iterator()) == 1);
    // Applied again over itself: the same bytes.
    const std::string first = slurp(bundle);
    CHECK(runCli({"apply", "client", rules, client.string()}, "", nullptr).status == 0 && slurp(bundle) == first);
    // A failed apply leaves the applied bundle as it was.
    CHECK(refused(runCli({"apply", "client", (own / "syntax").string(), client.string()}, "", nullptr), "client.star"));
    CHECK(slurp(bundle) == first);

    // Apply with no host directory: HOME/.nexus/<side>, which must exist; no home at all is refused.
    const fs::path home = work / "home";
    CHECK(refused(runCli({"apply", "server", rules}, "", home.string().c_str()), "does not exist; start Nexus"));
    fs::create_directories(home / ".nexus" / "server");
    const fs::path serverBundle = home / ".nexus" / "server" / "policy.bundle.json";
    CHECK(answered(runCli({"apply", "server", rules}, "", home.string().c_str()),
        "Applied server policy to " + serverBundle.string()));
    CHECK(nexus::policy::staleBundle("server", serverBundle.string()).empty());
    CHECK(refused(runCli({"apply", "server", rules}, "", nullptr), "missing home directory"));
    CHECK(refused(runCli({"apply", "server", rules, (work / "nowhere").string()}, "", nullptr), "does not exist"));

    // The raw ABI: a null argument, null argv with arguments, null input with a length of 0, and null out/err.
    {
        const char* args[] = {"apply", nullptr};
        char* out = nullptr;
        char* err = nullptr;
        CHECK(nexus_policy_cli_v1(2, args, nullptr, 0, nullptr, &out, &err) == 1 && out == nullptr && err != nullptr &&
            contains(err, "missing argument 1"));
        nexus_star_free_v1(err);
        err = nullptr;
        CHECK(nexus_policy_cli_v1(1, nullptr, nullptr, 0, nullptr, &out, &err) == 1 && err != nullptr &&
            contains(err, "missing arguments"));
        nexus_star_free_v1(err);
        CHECK(nexus_policy_cli_v1(0, nullptr, nullptr, 0, nullptr, nullptr, nullptr) == 1);
        const char* preview[] = {"preview", "client", rules.c_str(), "text_zoom"};
        const std::string context = R"({"current":0,"delta":-1,"min":-3,"max":4})";
        out = nullptr;
        err = nullptr;
        CHECK(nexus_policy_cli_v1(4, preview, reinterpret_cast<const std::uint8_t*>(context.data()), context.size(),
            nullptr, &out, &err) == 0 && err == nullptr && out != nullptr && std::string(out) == "-1");
        nexus_star_free_v1(out);
        CHECK(nexus_policy_cli_v1(4, preview, nullptr, 0, nullptr, nullptr, nullptr) == 1);   // no context: not JSON
        const char* bad[] = {"apply", "\xff", rules.c_str()};
        err = nullptr;
        CHECK(nexus_policy_cli_v1(3, bad, nullptr, 0, nullptr, nullptr, &err) == 1 && err != nullptr &&
            contains(err, "not UTF-8"));
        nexus_star_free_v1(err);
    }

    fs::remove_all(work);
    if (failures != 0) {
        std::fprintf(stderr, "policy_cli_test: %d failed\n", failures);
        return 1;
    }
    std::printf("policy_cli_test: ok\n");
    return 0;
}
