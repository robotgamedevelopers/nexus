#pragma once

#include "app/engine/macos_travel_lifecycle.h"

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>

namespace nexus::app::engine {

inline int run_travel_client(int argc, char** argv, EngineConfig cfg) {
    std::string server_host = "127.0.0.1";
    std::string connect_file;
    std::uint16_t port = 0;
    bool read_latest = false;
    SspClientOptions connection;
    connection.timeout_ms = 600000;
    cfg.fold_peer_talk = true;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--read-latest") {
            read_latest = true;
            continue;
        }
        if (arg != "--host" && arg != "--state-dir" && arg != "--repo-root" &&
            arg != "--connect-file" && arg != "--gateway-port" && arg != "--port" &&
            arg != "--text-session" && arg != "--max-ms") {
            std::fprintf(stderr, "Nexus.app: unsupported text-client option\n");
            return 2;
        }
        const std::string value = ++i < argc ? argv[i] : "";
        const auto invalid = [&]() {
            std::fprintf(stderr, "Nexus.app: invalid %s\n", arg.c_str());
            return 2;
        };
        if (value.empty() || value.rfind("--", 0) == 0) return invalid();
        if (arg == "--host") server_host = value;
        else if (arg == "--state-dir") cfg.state_dir = value;
        else if (arg == "--repo-root") cfg.repo_root = value;
        else if (arg == "--connect-file") connect_file = value;
        else {
            std::uint64_t n = 0;
            const auto end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, n);
            if (parsed.ec != std::errc{} || parsed.ptr != end) return invalid();
            if (arg == "--port") {
                if (n > 65535) return invalid();
                port = static_cast<std::uint16_t>(n);
            } else if (arg == "--gateway-port") {
                if (n < 1024 || n > 65534) return invalid();
                connection.gateway_port = static_cast<std::uint16_t>(n);
            } else if (arg == "--text-session") {
                if (!n) return invalid();
                connection.text_session = std::to_string(n);
            } else {
                if (!n || n > INT64_MAX) return invalid();
                connection.timeout_ms = static_cast<std::int64_t>(n);
            }
        }
    }
    if (connection.text_session.empty()) {
        std::fprintf(stderr, "Nexus.app: text-client requires --text-session\n");
        return 2;
    }
    if (cfg.state_dir.empty() || connect_file.empty() || cfg.repo_root.empty()) {
        std::fprintf(stderr, "Nexus.app: text-client requires --state-dir, --connect-file and bundled resources or --repo-root\n");
        return 2;
    }
    return run_macos_travel_client(std::move(cfg), server_host, port, connect_file,
                                   std::move(connection), read_latest);
}

}  // namespace nexus::app::engine
