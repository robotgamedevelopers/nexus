// nexus application, layer A7: standalone native C++17 MCP broker host executable (stdio or --dial-fd).
#include "app/broker/mcp_server.h"
#include "core/platform/platform.h"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

using nexus::app::broker::BrokerConfig;
using nexus::app::broker::CallerContext;
using nexus::app::broker::McpServer;

int usage() {
    std::cerr << "usage: nexus_broker_host --ai NAME --owner OWNER --session ID [--org ORG] [--account ACCT] [--admin] [--child] "
                 "[--dial-fd N | --stdio]\n";
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    CallerContext caller;
    bool use_stdio = false;
    bool has_dial = false;
    nexus::core::platform::native_handle dial_raw = nexus::core::platform::invalid_handle;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need = [&](std::string& dst) -> bool {
            if (i + 1 >= argc) return false;
            dst = argv[++i];
            return true;
        };
        if (arg == "--ai") {
            if (!need(caller.ai_name)) return usage();
        } else if (arg == "--owner") {
            if (!need(caller.owner)) return usage();
        } else if (arg == "--org") {
            if (!need(caller.workspace_org)) return usage();
        } else if (arg == "--account") {
            if (!need(caller.account)) return usage();
        } else if (arg == "--session") {
            if (!need(caller.session_id)) return usage();
        } else if (arg == "--admin") {
            caller.is_admin = true;
        } else if (arg == "--child") {
            caller.is_child = true;
        } else if (arg == "--stdio") {
            use_stdio = true;
        } else if (arg == "--dial-fd") {
            std::string raw;
            if (!need(raw)) return usage();
            char* end = nullptr;
            dial_raw = static_cast<nexus::core::platform::native_handle>(std::strtoll(raw.c_str(), &end, 10));
            if (end == raw.c_str() || *end != '\0') return usage();
            has_dial = true;
        } else {
            return usage();
        }
    }

    if (!caller.is_valid()) {
        std::cerr << "nexus_broker_host: --ai, --owner, and --session are required\n";
        return 2;
    }

    BrokerConfig cfg;
    McpServer server(std::move(cfg));

    if (has_dial) {
        nexus::core::platform::Handle dial_handle(dial_raw);
        const auto s = server.accept_and_serve_dial(dial_handle, caller);
        if (!s.ok() && s.code != nexus::core::platform::Code::closed) {
            std::cerr << s.what << "\n";
            return 1;
        }
        return 0;
    }

    if (use_stdio) {
        std::string line;
        while (std::getline(std::cin, line)) {
            if (line.empty()) continue;
            const std::string reply = server.handle_json(caller, line);
            if (!reply.empty()) std::cout << reply << "\n" << std::flush;
        }
        return 0;
    }

    std::cout << "ok ai=" << caller.ai_name << " domain=" << nexus::app::broker::access_domain_name(caller.access_domain())
              << " tools=" << server.tools().size() << "\n";
    return 0;
}
