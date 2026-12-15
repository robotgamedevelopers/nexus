// Unit tests of nexus core CLI argument validation and error handling (core/supervisor/cli.cpp).
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "check.h"
#include "supervisor/supervisor.h"

using namespace nexus::core;
namespace fs = std::filesystem;

namespace {

int run_verb(const std::vector<std::string>& args) {
    std::FILE* out = std::fopen("cli_out.tmp", "wb");
    std::FILE* err = std::fopen("cli_err.tmp", "wb");
    CHECK(out != nullptr && err != nullptr);
    const int rc = supervisor::recovery_verb(args, out, err);
    std::fclose(out);
    std::fclose(err);
    return rc;
}

std::string read_err() {
    std::string text;
    (void)platform::read_file("cli_err.tmp", 65536, text);
    return text;
}

}  // namespace

int main() {
    const std::string work_root = fs::absolute("cli_root").string();
    fs::remove_all(work_root);
    CHECK_OK(platform::durable_make_directory(work_root));

    // Usage / unknown verb.
    CHECK(run_verb({}) == 2);
    CHECK(run_verb({"no-such-verb"}) == 2);

    // Empty ROOT must be rejected with exit code 2 (never act on "/" + "/...").
    CHECK(run_verb({"status", ""}) == 2);
    CHECK(run_verb({"logs", ""}) == 2);
    CHECK(run_verb({"swap", "", "0123456789abcdef"}) == 2);
    CHECK(run_verb({"reset-record", ""}) == 2);
    CHECK(run_verb({"rollback", ""}) == 2);
    CHECK(run_verb({"last-good", ""}) == 2);
    CHECK(run_verb({"shun", "", "list"}) == 2);

    // `logs` line count must be strict positive integer 1..10000 (no whitespace, signs, trailing junk, overflow).
    for (const char* bad : {"", "0", "-1", "10001", " 10", "+10", "10abc", "99999999999999999999999"}) {
        CHECK(run_verb({"logs", work_root, bad}) == 2);
    }

    // `rollback` BUILD_ID validated before daemon RPC or record lookup; empty BUILD_ID refused (not treated as untargeted).
    CHECK(run_verb({"rollback", work_root, ""}) == 2);
    CHECK(run_verb({"rollback", work_root, "not-an-id"}) == 2);
    CHECK(run_verb({"rollback", work_root, "0123456789abcdef\nshutdown"}) == 2);

    // `shun` clear validates BUILD_ID and reason rejects control characters (no control-socket line injection).
    CHECK(run_verb({"shun", work_root, "clear", ""}) == 2);
    CHECK(run_verb({"shun", work_root, "clear", "bad\nshutdown"}) == 2);
    CHECK(run_verb({"shun", work_root, "0123456789abcdef", "bad\nshutdown"}) == 2);
    CHECK(run_verb({"shun", work_root, "0123456789abcdef", ""}) == 2);

    // `install` rejects missing/empty flags, empty positional args, and unknown --flag= forms.
    CHECK(run_verb({"install", "", "exe"}) == 2);
    CHECK(run_verb({"install", work_root, ""}) == 2);
    CHECK(run_verb({"install", "--root"}) == 2);
    CHECK(run_verb({"install", "--root", ""}) == 2);
    CHECK(run_verb({"install", "--root=" + work_root}) == 2);
    CHECK(run_verb({"install", "--root=", "--executable", "exe"}) == 2);
    CHECK(run_verb({"install", "--root", work_root, "--executable"}) == 2);
    CHECK(run_verb({"install", "--root", work_root, "--executable", ""}) == 2);
    CHECK(run_verb({"install", "--root", work_root, "--service", "launchd"}) == 2);
    CHECK(run_verb({"install", "--root", work_root, "--service", "", "/tmp/p"}) == 2);
    CHECK(run_verb({"install", "--root", work_root, "--service", "launchd", ""}) == 2);
    CHECK(run_verb({"install", "--unknown"}) == 2);

    // `place-app` rejects empty flag values, inverted/bad --state-epoch, and missing args.
    CHECK(run_verb({"place-app", "--root", "", "--app", "lib"}) == 2);
    CHECK(run_verb({"place-app", "--root", work_root, "--app", ""}) == 2);
    CHECK(run_verb({"place-app", "--root", work_root, "--app"}) == 2);
    CHECK(run_verb({"place-app", "--root", work_root, "--app", "lib", "--signature", ""}) == 2);
    CHECK(run_verb({"place-app", "--root", work_root, "--app", "lib", "--sign-seeds", ""}) == 2);
    CHECK(run_verb({"place-app", "--root", work_root, "--app", "lib", "--state-epoch", "1"}) == 2);
    CHECK(run_verb({"place-app", "--root", work_root, "--app", "lib", "--state-epoch", "5", "3"}) == 2);
    CHECK(run_verb({"place-app", "--root", work_root, "--app", "lib", "--state-epoch", "-1", "1"}) == 2);
    CHECK(run_verb({"place-app", "--root", work_root, "--app", "lib", "--state-epoch", "18446744073709551616", "1"}) == 2);

    // `service-config` rejects empty flag values, missing flag values, and invalid kind; accepts valid invocation.
    CHECK(run_verb({"service-config", "--root", ""}) == 2);
    CHECK(run_verb({"service-config", "--root", work_root, "--kind", ""}) == 2);
    CHECK(run_verb({"service-config", "--root", work_root, "--output", ""}) == 2);
    CHECK(run_verb({"service-config", "--root", work_root, "--kind"}) == 2);
    CHECK(run_verb({"service-config", "--root", work_root, "--kind", "systemd"}) == 0);
    CHECK(read_err().empty());

    fs::remove("cli_out.tmp");
    fs::remove("cli_err.tmp");
    fs::remove_all(work_root);
    return check::finish("core_cli_test");
}
