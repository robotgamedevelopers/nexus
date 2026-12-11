// nexus application, layer A7: standalone native C++17 MCP broker host executable (stdio or --dial-fd).
#include "app/broker/mcp_server.h"
#include "core/platform/platform.h"

#include <cstdlib>
#include <iostream>
#include <string>

#if !defined(_WIN32)
#include <cerrno>
#include <unistd.h>
#endif

namespace {

using nexus::app::broker::BrokerConfig;
using nexus::app::broker::CallerContext;
using nexus::app::broker::HostProcessRunner;
using nexus::app::broker::McpServer;
using nexus::app::broker::SecretString;

std::string read_host_env(const char* name) {
#if defined(_WIN32)
    char* val = nullptr; std::size_t len = 0;
    if (_dupenv_s(&val, &len, name) != 0 || val == nullptr) return {};
    std::string out(val); std::free(val); return out;
#else
    const char* raw = std::getenv(name);
    return raw != nullptr ? std::string(raw) : std::string();
#endif
}

// --auth-fd N: the server's HMAC key and this session's token come on an inherited descriptor, as "KEY\nTOKEN\n",
// and never touch the environment (which /proc/<pid>/environ shows to every process of the same uid). The descriptor
// is read to its end (at most 4 KiB) and closed.
bool read_auth_fd(long fd, SecretString& key, SecretString& token) {
#if defined(_WIN32)
    (void)fd; (void)key; (void)token;
    std::cerr << "nexus_broker_host: --auth-fd is not supported on Windows; pass the key in the environment\n";
    return false;
#else
    SecretString all;
    all.reserve(4096);
    char buf[512];
    while (all.size() < 4096u) {
        const ssize_t n = ::read(static_cast<int>(fd), buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        all.append(std::string_view(buf, static_cast<std::size_t>(n)));
    }
    nexus::app::broker::secure_wipe(buf, sizeof buf);
    ::close(static_cast<int>(fd));
    const std::string_view v = all.view();
    const std::size_t nl = v.find('\n');
    if (nl == std::string_view::npos) return false;
    std::string_view tok = v.substr(nl + 1);
    while (!tok.empty() && (tok.back() == '\n' || tok.back() == '\r')) tok.remove_suffix(1);
    key.assign(v.substr(0, nl));
    token.assign(tok);
    return !key.empty();
#endif
}

void collect_safe_host_env(std::vector<std::string>& dst) {
    for (const char* k : {"PATH", "HOME", "LANG", "TMPDIR", "NOVA_BUS_REDIS", "NOVA_BUS_USER", "NOVA_SPRINT_ADDR", "NOVA_CONFIG_DB"}) {
        const std::string v = read_host_env(k);
        if (!v.empty()) dst.push_back(std::string(k) + "=" + v);
    }
}

int usage() {
    std::cerr << "usage: nexus_broker_host --ai NAME --owner OWNER --session ID [--org ORG] [--account ACCT] [--admin] [--child] "
                 "[--nova-bin-dir DIR] [--auth-fd N] [--dial-fd N | --stdio]\n";
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    CallerContext caller;
    bool use_stdio = false;
    bool has_dial = false;
    std::string nova_bin_dir;
    long auth_fd = -1;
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
        else if (arg == "--auth-fd") {
            std::string raw;
            if (!need(raw)) return usage();
            char* end = nullptr;
            auth_fd = std::strtol(raw.c_str(), &end, 10);
            if (end == raw.c_str() || *end != '\0' || auth_fd < 0) return usage();
        }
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

    // F8: the server HMAC key and session capability token, as SecretStrings. From --auth-fd when given; else from the
    // environment, whose value bytes are overwritten in place before unsetenv (take_and_scrub_env). Both variables are
    // scrubbed either way, so a key left in the environment by a caller never stays readable there.
    SecretString hmac_key = nexus::app::broker::take_and_scrub_env("NEXUS_BROKER_HMAC_KEY");
    SecretString auth_token = nexus::app::broker::take_and_scrub_env("NEXUS_BROKER_AUTH_TOKEN");
    if (auth_fd >= 0 && !read_auth_fd(auth_fd, hmac_key, auth_token)) {
        std::cerr << "nexus_broker_host: --auth-fd gave no KEY\\nTOKEN pair\n";
        return 1;
    }

    // Require cryptographic server-minted session authentication for all active transport modes or --admin privilege.
    if (use_stdio || has_dial || caller.is_admin) {
        if (!nexus::app::broker::verify_broker_session_token(hmac_key, caller, auth_token)) {
            std::cerr << "nexus_broker_host: AUTH REFUSED: valid server-minted NEXUS_BROKER_AUTH_TOKEN required\n";
            return 1;
        }
    }

    HostProcessRunner host_runner;
    BrokerConfig cfg;
    cfg.directory.nova_bin_dir = std::move(nova_bin_dir);
    cfg.process_runner = &host_runner;
    // SecretString moves zero the object moved from (a short string's bytes live inside it), so no copy is left here.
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
