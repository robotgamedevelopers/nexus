// nexus application, layer A7: standalone native C++17 MCP broker host executable (stdio or --dial-fd).
#include "app/broker/mcp_server.h"
#include "core/platform/platform.h"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

#if defined(__APPLE__)
#include <crt_externs.h>
#elif !defined(_WIN32)
extern char** environ;
#endif

namespace {

using nexus::app::broker::BrokerConfig;
using nexus::app::broker::CallerContext;
using nexus::app::broker::HostProcessRunner;
using nexus::app::broker::McpServer;

void wipe_bytes(char* ptr, std::size_t len) noexcept {
    if (ptr == nullptr || len == 0) return;
    volatile char* vp = ptr;
    for (std::size_t i = 0; i < len; ++i) vp[i] = '\0';
}

void wipe_string(std::string& s) noexcept {
    if (!s.empty()) {
        wipe_bytes(&s[0], s.size());
        s.clear();
    }
}

std::string read_host_env(const char* name) {
#if defined(_WIN32)
    char* val = nullptr; std::size_t len = 0;
    if (_dupenv_s(&val, &len, name) != 0 || val == nullptr) return {};
    std::string out(val);
    wipe_bytes(val, std::strlen(val));
    std::free(val);
    return out;
#else
    const char* raw = std::getenv(name);
    return raw != nullptr ? std::string(raw) : std::string();
#endif
}

// fable-whole.md L6: zero secret bytes directly in the process's initial environment block
// (/proc/<pid>/environ, ps eww) BEFORE unsetting the entry so the HMAC key and auth token
// cannot be read back from initial environment memory.
std::string take_and_scrub_env(const char* name) {
    std::string out = read_host_env(name);
#if defined(_WIN32)
    _putenv_s(name, "");
#else
    const std::size_t name_len = std::strlen(name);
#if defined(__APPLE__)
    char** envp = *_NSGetEnviron();
#else
    char** envp = environ;
#endif
    if (envp != nullptr) {
        for (char** cur = envp; *cur != nullptr; ++cur) {
            char* entry = *cur;
            if (std::strncmp(entry, name, name_len) == 0 && entry[name_len] == '=') {
                char* val = entry + name_len + 1;
                wipe_bytes(val, std::strlen(val));
            }
        }
    }
    ::unsetenv(name);
#endif
    return out;
}

void collect_safe_host_env(std::vector<std::string>& dst) {
    for (const char* k : {"PATH", "HOME", "LANG", "TMPDIR", "NOVA_BUS_REDIS", "NOVA_BUS_USER", "NOVA_SPRINT_ADDR", "NOVA_CONFIG_DB"}) {
        const std::string v = read_host_env(k);
        if (!v.empty()) dst.push_back(std::string(k) + "=" + v);
    }
}

int usage() {
    std::cerr << "usage: nexus_broker_host --ai NAME --owner OWNER --session ID [--org ORG] [--account ACCT] [--admin] [--child] "
                 "[--nova-bin-dir DIR] [--dial-fd N | --stdio]\n";
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    CallerContext caller;
    bool use_stdio = false;
    bool has_dial = false;
    std::string nova_bin_dir;
    nexus::core::platform::native_handle dial_raw = nexus::core::platform::invalid_handle;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need = [&](std::string& dst) -> bool {
            if (i + 1 >= argc) return false;
            dst = argv[++i];
            return true;
        };
        if (arg == "--ai") { if (!need(caller.ai_name)) return usage(); }
        else if (arg == "--owner") { if (!need(caller.owner)) return usage(); }
        else if (arg == "--org") { if (!need(caller.workspace_org)) return usage(); }
        else if (arg == "--account") { if (!need(caller.account)) return usage(); }
        else if (arg == "--session") { if (!need(caller.session_id)) return usage(); }
        else if (arg == "--nova-bin-dir") { if (!need(nova_bin_dir)) return usage(); }
        else if (arg == "--admin") caller.is_admin = true;
        else if (arg == "--child") caller.is_child = true;
        else if (arg == "--stdio") use_stdio = true;
        else if (arg == "--dial-fd") {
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

    // F8: Immediately extract and scrub server HMAC key + session capability token from process environment.
    std::string hmac_key = take_and_scrub_env("NEXUS_BROKER_HMAC_KEY");
    std::string auth_token = take_and_scrub_env("NEXUS_BROKER_AUTH_TOKEN");

    // Require cryptographic server-minted session authentication for all active transport modes or --admin privilege.
    if (use_stdio || has_dial || caller.is_admin) {
        if (!nexus::app::broker::verify_broker_session_token(hmac_key, caller, auth_token)) {
            wipe_string(hmac_key);
            wipe_string(auth_token);
            std::cerr << "nexus_broker_host: AUTH REFUSED: valid server-minted NEXUS_BROKER_AUTH_TOKEN required\n";
            return 1;
        }
    }

    HostProcessRunner host_runner;
    BrokerConfig cfg;
    cfg.directory.nova_bin_dir = std::move(nova_bin_dir);
    cfg.process_runner = &host_runner;
    cfg.broker_hmac_key = std::move(hmac_key);
    cfg.presented_auth_token = std::move(auth_token);
    collect_safe_host_env(cfg.inherited_env);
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
