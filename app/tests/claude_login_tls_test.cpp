// Renewing a Claude sign-in and looking its usage up over the TLS library this build links, against a local server with a
// certificate made at run time (label functional): the requests as the provider would get them, the renewed pair stored in
// a real vault, and a server that is not trusted, or offers no post-quantum key exchange, sent nothing. Made-up tokens.
//
// With no TLS library linked it cannot run: it says so in one line, which its registration then expects, and exits 1.
#include "app/engine/claude_usage.h"
#include "app/outbound/tests/check.h"
#include "claude_renewal_rig.h"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <mutex>

#if defined(NEXUS_OUTBOUND_OPENSSL)
#include "local_tls_server.h"

namespace {

using namespace renewal_rig;

std::uint64_t steady_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

// The provider: its token endpoint and its usage endpoint, and every request it was sent.
struct Service {
    std::mutex lock;
    Provider provider;
    std::vector<std::string> requests;
    std::string answer(const std::string& request) {
        const std::lock_guard<std::mutex> held(lock);
        requests.push_back(request);
        if (request.rfind("POST /v1/oauth/token ", 0) == 0) return provider.answer(request);
        if (request.rfind("GET /api/oauth/usage ", 0) == 0) return fake::ok_response(R"({"seven_day":{"utilization":37.2}})");
        return fake::ok_response("{}", "404 Not Found");
    }
};

engine::RenewalResult renew(const Vault& vault, outbound::TlsBackend& backend, const std::string& url, double now) {
    engine::VaultClaudeSignInStore store(vault.where(), {});
    engine::HttpsTokenEndpoint endpoint(backend, steady_ms);
    engine::RenewalAsk ask;
    ask.now_ms = now;
    const std::atomic<bool> cancel{false};
    return engine::renew_claude_sign_in(
        {store, endpoint, [&] { return std::optional(drivers::claude_renewal::OAuthSettings{url, "made-up-client"}); }, {}}, ask,
        cancel);
}

void run() {
    constexpr double kStart = 1.8e12;
    Vault vault("claude-login-tls/vault");
    CHECK(vault.ok);
    const std::string name = engine::verified_claude_secret_name("work");
    CHECK(vault.put("server", name, record_of(1, kStart)));
    const double later = kStart + 24.0 * 3600 * 1000;

    local_tls::Ca ca;
    Service service;
    const auto answer = [&](const std::string& request) { return service.answer(request); };
    local_tls::Server server(ca.leaf("localhost"), answer);
    std::string why;
    const auto trusting = outbound::make_test_tls_backend(ca.pem(), why);
    CHECK_MSG(trusting != nullptr, why);
    const auto system = outbound::make_system_tls_backend(why);
    CHECK_MSG(system != nullptr, why);

    // A server this machine does not trust, and one with a classical key exchange alone: nothing leaves, so the login is kept.
    {
        local_tls::Server classical(ca.leaf("localhost"), answer, "X25519");
        for (const auto& [backend, url] : {std::pair{system.get(), server.at("/v1/oauth/token")},
                                           std::pair{trusting.get(), classical.at("/v1/oauth/token")}}) {
            const auto end = renew(vault, *backend, url, later);
            CHECK(end.outcome == engine::RenewalOutcome::deferred && !end.why.empty());
            std::printf("refused as it should be: %s\n", end.why.c_str());
        }
        CHECK(service.requests.empty());
        CHECK(vault.get("server", name).find(refresh_of(1)) != std::string::npos);
    }

    const auto end = renew(vault, *trusting, server.at("/v1/oauth/token"), later);
    CHECK_MSG(end.outcome == engine::RenewalOutcome::renewed, end.why);
    CHECK(service.provider.requests == 1 && end.access_token.view_utf8() == access_of(2));
    const std::string stored = vault.get("server", name);
    CHECK(stored.find(refresh_of(2)) != std::string::npos && stored.find(refresh_of(1)) == std::string::npos);

    engine::HttpsUsageEndpoint usage(*trusting, steady_ms, server.at("/api/oauth/usage"));
    const std::atomic<bool> cancel{false};
    const auto got = usage.usage(end.access_token, cancel);
    CHECK_MSG(got.status == 200, got.why);
    const auto reading = engine::read_claude_usage(got.body);
    CHECK(reading && reading->weekly == 38);
    CHECK(service.requests.size() == 2);
    CHECK(service.requests.back().find("Bearer " + access_of(2)) != std::string::npos);
    engine::HttpsUsageEndpoint untrusted(*system, steady_ms, server.at("/api/oauth/usage"));
    CHECK(untrusted.usage(end.access_token, cancel).status == 0);
    CHECK(service.requests.size() == 2);
}

}  // namespace
#endif

int main() {
#if defined(NEXUS_OUTBOUND_OPENSSL)
    std::signal(SIGPIPE, SIG_IGN);
    run();
    return check::finish("claude_login_tls");
#else
    std::printf("claude_login_tls: EXPECTED TO FAIL: no TLS backend\n");
    return 1;
#endif
}
