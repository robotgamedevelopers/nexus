// Unit tests of nexus-engine CLI parsing and numeric/flag validation (app/engine/engine_cli.h).
#include "app/engine/engine_cli.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#define CLI_CHECK(cond)                                                                           \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            std::fprintf(stderr, "ENGINE CLI TEST FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                                         \
        }                                                                                         \
    } while (0)

namespace {

using nexus::app::engine::EngineCliArgs;
using nexus::app::engine::parse_engine_cli;

int run_parse(const std::vector<std::string>& args, EngineCliArgs& out) {
    std::vector<const char*> ptrs;
    ptrs.reserve(args.size());
    for (const auto& a : args) ptrs.push_back(a.c_str());
    std::FILE* err = std::fopen("engine_cli_err.tmp", "wb");
    CLI_CHECK(err != nullptr);
    const int rc = parse_engine_cli(static_cast<int>(ptrs.size()), ptrs.data(), out, err);
    std::fclose(err);
    return rc;
}

}  // namespace

int main() {
    EngineCliArgs out;

    // Missing or empty mode.
    CLI_CHECK(run_parse({"nexus-engine"}, out) == 2);
    CLI_CHECK(run_parse({"nexus-engine", ""}, out) == 2);

    // Valid space-separated and --flag=val forms.
    CLI_CHECK(run_parse({"nexus-engine", "ssp-server", "--state-dir", "/tmp/s", "--bind", "127.0.0.1",
                         "--port", "65535", "--max-ms", "9223372036854775807", "--print-connect"}, out) == 0);
    CLI_CHECK(out.mode == "ssp-server");
    CLI_CHECK(out.cfg.state_dir == "/tmp/s");
    CLI_CHECK(out.bind_host == "127.0.0.1");
    CLI_CHECK(out.port == 65535);
    CLI_CHECK(out.max_ms == 9223372036854775807LL);
    CLI_CHECK(out.print_connect);

    CLI_CHECK(run_parse({"nexus-engine", "server", "--connection-fd=3", "--expected-held=4294967295",
                         "--heartbeat-timeout-ms=18446744073709551615", "--expect-handover"}, out) == 0);
    CLI_CHECK(out.conn_fd == 3);
    CLI_CHECK(out.expected_held == 4294967295u);
    CLI_CHECK(out.hb_timeout_ms == 18446744073709551615ULL);
    CLI_CHECK(out.expect_handover);

    // Zero is valid for numeric flags.
    CLI_CHECK(run_parse({"nexus-engine", "ssp-client", "--port", "0", "--max-ms", "0",
                         "--connection-fd", "0", "--expected-held", "0", "--heartbeat-timeout-ms", "0"}, out) == 0);
    CLI_CHECK(out.port == 0 && out.max_ms == 0 && out.conn_fd == 0 && out.expected_held == 0 && out.hb_timeout_ms == 0);

    // Missing value at argc - 1 must fail with exit code 2.
    for (const char* flag : {"--state-dir", "--repo-root", "--module", "--bind", "--host", "--port",
                             "--connect-file", "--ready-file", "--max-ms", "--connection-fd",
                             "--expected-held", "--heartbeat-timeout-ms", "--home-dir",
                             "--v1-server-dir", "--v1-client-dir", "--v2-root-dir",
                             "--server-unit", "--macos-plist", "--service-ctl", "--launchd-domain"}) {
        CLI_CHECK(run_parse({"nexus-engine", "ssp-server", flag}, out) == 2);
        CLI_CHECK(run_parse({"nexus-engine", "ssp-server", flag, ""}, out) == 2);
        CLI_CHECK(run_parse({"nexus-engine", "ssp-server", std::string(flag) + "="}, out) == 2);
    }

    // Boolean flags must not accept =val.
    for (const char* bflag : {"--print-connect", "--expect-handover", "--shutdown",
                              "--ephemeral-state", "--dry-run", "--rollback"}) {
        CLI_CHECK(run_parse({"nexus-engine", "server", std::string(bflag) + "=true"}, out) == 2);
        CLI_CHECK(run_parse({"nexus-engine", "server", std::string(bflag) + "="}, out) == 2);
    }

    // Unknown options, stray positional args, and banned --key-hex.
    CLI_CHECK(run_parse({"nexus-engine", "ssp-server", "--prot", "9000"}, out) == 2);
    CLI_CHECK(run_parse({"nexus-engine", "ssp-server", "stray"}, out) == 2);
    CLI_CHECK(run_parse({"nexus-engine", "ssp-server", "--key-hex"}, out) == 2);
    CLI_CHECK(run_parse({"nexus-engine", "ssp-server", "--key-hex=00"}, out) == 2);

    // Port overflow, negative, sign, non-numeric, trailing garbage.
    for (const char* bad_port : {"-1", "+80", "65536", "70000", "8080abc", "abc", "99999999999999999999999"}) {
        CLI_CHECK(run_parse({"nexus-engine", "ssp-server", "--port", bad_port}, out) == 2);
    }

    // --max-ms negative, overflow, trailing garbage.
    for (const char* bad_ms : {"-1", "-5", "9223372036854775808", "100ms", "abc"}) {
        CLI_CHECK(run_parse({"nexus-engine", "ssp-server", "--max-ms", bad_ms}, out) == 2);
    }

    // --connection-fd negative, overflow, non-numeric.
    for (const char* bad_fd : {"-1", "9223372036854775808", "3abc", "abc"}) {
        CLI_CHECK(run_parse({"nexus-engine", "server", "--connection-fd", bad_fd}, out) == 2);
    }

    // --expected-held negative, uint32 overflow, trailing garbage.
    for (const char* bad_held : {"-1", "4294967296", "1x", "abc"}) {
        CLI_CHECK(run_parse({"nexus-engine", "server", "--expected-held", bad_held}, out) == 2);
    }

    // --heartbeat-timeout-ms negative, uint64 overflow, trailing garbage.
    for (const char* bad_hb : {"-1", "18446744073709551616", "5s", "abc"}) {
        CLI_CHECK(run_parse({"nexus-engine", "server", "--heartbeat-timeout-ms", bad_hb}, out) == 2);
    }

    std::remove("engine_cli_err.tmp");
    std::printf("[PASS] engine_cli_test\n");
    return 0;
}
