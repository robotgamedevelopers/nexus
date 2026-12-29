#pragma once

#include "app/tests/desktop_test_harness.h"
#include "app/starlark/json_lite.h"

#include <array>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

inline void day_config(const std::filesystem::path &state, bool backup) {
    namespace fs = std::filesystem;
    using nexus::app::test::write_fixture;
    using nexus::starlark::detail::json_escape;
    constexpr std::array<std::string_view, 5> seats{"claude", "codex", "antigravity", "grok", "muse"};

    const auto config = state / "nexus-config";
    const auto binaries = fs::absolute(state / "harness-binaries");
    fs::create_directories(config);
    fs::create_directories(binaries);
    fs::create_directories(state / "login-home");

    std::string accounts = R"({"version":3,"owner":"pat","accounts":[)";
    std::string roster = R"({"version":2,"ais":[)";
    std::string launch = R"({"version":1,"binaries":{)";
    for (const auto seat : seats) {
        if (seat != seats.front()) {
            accounts += ',';
            roster += ',';
            launch += ',';
        }
        const auto name = json_escape(seat);
        const auto account = json_escape(std::string(seat) + "-fixture");
        accounts += R"({"name":)" + account + R"(,"provider":)" + name + R"(,"billing":"subscription"})";
        if (seat == "codex")
            accounts += R"(,{"name":"altcodex","provider":"codex","billing":"subscription"})";
        if (seat == "claude")
            accounts += R"(,{"name":"altclaude","provider":"claude","billing":"subscription"})";
#ifdef TOOL_DAY
        (void)backup;
        const auto alt = json_escape("alt" + std::string(seat));
        if (seat != "claude" && seat != "codex")
            accounts += R"(,{"name":)" + alt + R"(,"provider":)" + name + R"(,"billing":"subscription"})";
        const std::string more = "," + alt;
#else
        const std::string more = seat == "codex" ? R"(,"altcodex")" : seat == "claude" && backup ? R"(,"altclaude")" : "";
#endif
        roster += R"({"name":)" + json_escape("ai-" + std::string(seat)) + R"(,"accounts":[)" + account + more +
                  R"(],"default":)" + account + R"(,"admin":true,"memory":false})";
        const auto binary = binaries / seat;
        launch += name + ':' + json_escape(binary.string());
        // Launch is intercepted by the mock host. An accidental real launch cannot act as a driver.
        write_fixture(binary, "#!/bin/sh\nexit 126\n");
#if !defined(_WIN32)
        fs::permissions(binary, fs::perms::owner_all);
#endif
    }
    write_fixture(config / "accounts.json", accounts + "]}");
    write_fixture(config / "ais.json", roster + "]}");
    write_fixture(config / "driver-launch.json", launch + "}}");
    nexus::app::test::store_claude_fixture_tokens(config);
#if defined(__linux__)
    const auto wall = binaries / "nexus-wall-exec";
    write_fixture(wall, "#!/bin/sh\nexit 126\n");
    fs::permissions(wall, fs::perms::owner_all);
#endif
}

// The fixture has one seat per harness. Room paths can end in a tab ID.
inline std::string day_seat(const nexus::app::drivers::HarnessLaunchSpec &spec) {
    return std::string(nexus::app::drivers::harness_name(spec.harness));
}

inline void day_options(nexus::app::engine::EngineConfig &cfg) {
    namespace fs = std::filesystem;
    const auto state = fs::path(cfg.state_dir);
    static const std::map<std::string, std::string> fixture_env;
    cfg.driver_env_override = &fixture_env;
    cfg.login_home = (state / "login-home").string();
    cfg.day1_bridge_nova_clis = false;
    cfg.local_roster_window = true;
    cfg.login_reach_override = [](const std::string &) { return std::string{}; };
#if defined(__linux__)
    cfg.wall_exec_bin = fs::absolute(state / "harness-binaries" / "nexus-wall-exec").string();
#endif
}
