#pragma once

#include "app/engine/engine.h"

#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>

namespace nexus::app::engine {

inline int run_macos_travel_client(EngineConfig cfg, const std::string& server_host,
                                   std::uint16_t port, const std::string& connect_file,
                                   SspClientOptions connection, bool read_latest) {
    if (connection.text_session.empty() || connection.timeout_ms <= 0 || connect_file.empty()) {
        std::fprintf(stderr, "Nexus.app: text-client requires --text-session, --connect-file and a positive timeout\n");
        return 2;
    }
    cfg.fold_peer_talk = true;
    connection.prompt.clear();  // An empty prompt requests the last completed reply.
    if (!read_latest && (!std::getline(std::cin, connection.prompt) || connection.prompt.empty() ||
                         connection.prompt.front() == '/')) {
        std::fprintf(stderr, "Nexus.app: expected one plain text prompt on stdin\n");
        return 2;
    }

    core::link::ConnectInfo info;
    if (const auto st = read_connect_file(connect_file, info); !st.ok()) {
        std::fprintf(stderr, "Nexus.app: %s\n", st.what.c_str());
        return 2;
    }
    if (port == 0) port = info.port;
    // The engine handles reconnects within this call. Restarting could submit the prompt twice.
    SspClientReport report;
    const auto status = run_ssp_client(cfg, server_host, port, info.key, false, report, connection);
    core::link::secure_zero(info.key.data(), info.key.size());
    if (!status.ok()) {
        std::fprintf(stderr, "Nexus.app text-client failed: %s\n", status.what.c_str());
        return 1;
    }
    return 0;
}

}  // namespace nexus::app::engine
