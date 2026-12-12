#pragma once

#include "app/engine/engine.h"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>

namespace nexus::app::engine {

struct EngineCliArgs {
    std::string mode;
    EngineConfig cfg;
    std::string module_path;
    std::string bind_host = "127.0.0.1";  // loopback unless --bind names the tailnet address; never a wildcard
    std::string server_host = "127.0.0.1";
    std::string ready_file;
    std::string connect_file;
    bool print_connect = false;
    std::uint16_t port = 0;
    std::int64_t max_ms = 30000;
    std::intptr_t conn_fd = nexus::core::platform::invalid_handle;
    bool expect_handover = false;
    bool send_shutdown = false;
    bool ephemeral_state = false;
    bool cutover_dry_run = false;
    bool cutover_rollback = false;
    std::string home_dir;
    std::string v1_server_dir;
    std::string v1_client_dir;
    std::string v2_root_dir;
    std::string server_unit_path;
    std::string macos_plist_path;
    std::string service_ctl_bin;
    std::string launchd_domain;
    std::uint32_t expected_held = 0;
    std::uint64_t hb_timeout_ms = 0;
};

inline bool parse_u64_strict(const std::string& s, std::uint64_t& out) {
    if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos) return false;
    errno = 0;
    char* end = nullptr;
    const unsigned long long v = std::strtoull(s.c_str(), &end, 10);
    if (errno == ERANGE || end == nullptr || *end != '\0') return false;
    out = static_cast<std::uint64_t>(v);
    return true;
}

inline int parse_engine_cli(int argc, const char* const* argv, EngineCliArgs& out, std::FILE* err = stderr) {
    out = EngineCliArgs{};
    if (argc < 2 || argv == nullptr || argv[1] == nullptr || argv[1][0] == '\0') {
        std::fprintf(err,
                     "usage: nexus-engine <server|window|ssp-server|ssp-client|cutover|self-check> [options]\n");
        return 2;
    }

    out.mode = argv[1];
    for (int i = 2; i < argc; ++i) {
        if (argv[i] == nullptr) {
            std::fprintf(err, "nexus-engine: null argument at index %d\n", i);
            return 2;
        }
        const std::string raw = argv[i];
        const std::size_t eq = raw.find('=');
        const bool has_eq = (eq != std::string::npos);
        const std::string flag = has_eq ? raw.substr(0, eq) : raw;

        if (flag == "--key-hex") {
            std::fprintf(err, "nexus-engine: --key-hex is gone: a key on the command line is readable by every local "
                              "user (ps); the server keeps its key in <state-dir>/link.key and the client reads "
                              "--connect-file\n");
            return 2;
        }

        auto is_bool_flag = [](const std::string& f) {
            return f == "--print-connect" || f == "--expect-handover" || f == "--shutdown" ||
                   f == "--ephemeral-state" || f == "--dry-run" || f == "--rollback";
        };
        if (is_bool_flag(flag)) {
            if (has_eq) {
                std::fprintf(err, "nexus-engine: option '%s' takes no value\n", flag.c_str());
                return 2;
            }
            if (flag == "--print-connect") out.print_connect = true;
            else if (flag == "--expect-handover") out.expect_handover = true;
            else if (flag == "--shutdown") out.send_shutdown = true;
            else if (flag == "--ephemeral-state") out.ephemeral_state = true;
            else if (flag == "--dry-run") out.cutover_dry_run = true;
            else if (flag == "--rollback") out.cutover_rollback = true;
            continue;
        }

        auto is_value_flag = [](const std::string& f) {
            return f == "--state-dir" || f == "--repo-root" || f == "--module" || f == "--bind" ||
                   f == "--host" || f == "--port" || f == "--connect-file" || f == "--ready-file" ||
                   f == "--max-ms" || f == "--connection-fd" || f == "--expected-held" ||
                   f == "--heartbeat-timeout-ms" || f == "--home-dir" || f == "--v1-server-dir" ||
                   f == "--v1-client-dir" || f == "--v2-root-dir" || f == "--server-unit" ||
                   f == "--macos-plist" || f == "--service-ctl" || f == "--launchd-domain";
        };
        if (!is_value_flag(flag)) {
            std::fprintf(err, "nexus-engine: unknown option '%s'\n", raw.c_str());
            return 2;
        }

        std::string val;
        if (has_eq) {
            val = raw.substr(eq + 1);
        } else {
            if (i + 1 >= argc || argv[i + 1] == nullptr) {
                std::fprintf(err, "nexus-engine: missing value for '%s'\n", flag.c_str());
                return 2;
            }
            val = argv[++i];
        }
        if (val.empty()) {
            std::fprintf(err, "nexus-engine: empty value for '%s'\n", flag.c_str());
            return 2;
        }

        if (flag == "--state-dir") out.cfg.state_dir = val;
        else if (flag == "--repo-root") out.cfg.repo_root = val;
        else if (flag == "--module") out.module_path = val;
        else if (flag == "--bind") out.bind_host = val;
        else if (flag == "--host") out.server_host = val;
        else if (flag == "--connect-file") out.connect_file = val;
        else if (flag == "--ready-file") out.ready_file = val;
        else if (flag == "--home-dir") out.home_dir = val;
        else if (flag == "--v1-server-dir") out.v1_server_dir = val;
        else if (flag == "--v1-client-dir") out.v1_client_dir = val;
        else if (flag == "--v2-root-dir") out.v2_root_dir = val;
        else if (flag == "--server-unit") out.server_unit_path = val;
        else if (flag == "--macos-plist") out.macos_plist_path = val;
        else if (flag == "--service-ctl") out.service_ctl_bin = val;
        else if (flag == "--launchd-domain") out.launchd_domain = val;
        else if (flag == "--port") {
            std::uint64_t v = 0;
            if (!parse_u64_strict(val, v) || v > 65535u) {
                std::fprintf(err, "nexus-engine: invalid --port '%s' (expected 0..65535)\n", val.c_str());
                return 2;
            }
            out.port = static_cast<std::uint16_t>(v);
        } else if (flag == "--max-ms") {
            std::uint64_t v = 0;
            if (!parse_u64_strict(val, v) ||
                v > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
                std::fprintf(err, "nexus-engine: invalid --max-ms '%s'\n", val.c_str());
                return 2;
            }
            out.max_ms = static_cast<std::int64_t>(v);
        } else if (flag == "--connection-fd") {
            std::uint64_t v = 0;
            if (!parse_u64_strict(val, v) ||
                v > static_cast<std::uint64_t>(std::numeric_limits<std::intptr_t>::max())) {
                std::fprintf(err, "nexus-engine: invalid --connection-fd '%s'\n", val.c_str());
                return 2;
            }
            out.conn_fd = static_cast<std::intptr_t>(v);
        } else if (flag == "--expected-held") {
            std::uint64_t v = 0;
            if (!parse_u64_strict(val, v) ||
                v > static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max())) {
                std::fprintf(err, "nexus-engine: invalid --expected-held '%s'\n", val.c_str());
                return 2;
            }
            out.expected_held = static_cast<std::uint32_t>(v);
        } else if (flag == "--heartbeat-timeout-ms") {
            std::uint64_t v = 0;
            if (!parse_u64_strict(val, v)) {
                std::fprintf(err, "nexus-engine: invalid --heartbeat-timeout-ms '%s'\n", val.c_str());
                return 2;
            }
            out.hb_timeout_ms = v;
        }
    }
    return 0;
}

}  // namespace nexus::app::engine
