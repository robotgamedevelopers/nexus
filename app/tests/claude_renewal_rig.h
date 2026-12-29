// What the renewal's tests share: a made-up provider that rotates refresh tokens as Claude's does (one it already took
// ends the whole login), behind the fake TLS backend, and a vault of made-up sign-ins on disk. No socket, no real
// account, no real time.
#pragma once

#include "app/engine/claude_renewer.h"
#include "app/outbound/tests/fake_tls.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace renewal_rig {

namespace fs = std::filesystem;
using namespace nexus::app;
using engine::RenewalPhase;

inline constexpr double kLifeMs = 8.0 * 3600.0 * 1000.0;
inline constexpr const char* kCli =
    "x{BASE_API_URL:\"https://api.anthropic.com\",TOKEN_URL:\"https://platform.claude.com/v1/oauth/token\","
    "CLIENT_ID:\"00000000-1111-2222-3333-444444444444\"}";

inline std::string access_of(int grant) { return "made-up-access-token-number-" + std::to_string(grant) + "-end"; }
inline std::string refresh_of(int grant) { return "made-up-refresh-token-number-" + std::to_string(grant) + "-end"; }

// v1's verified-claude.json, as its helper writes it.
inline std::string record_of(int grant, double obtained, const std::string& extra = {}) {
    return "{\"version\":1,\"email\":\"person@example.test\",\"credential\":{\"accessToken\":\"" + access_of(grant) +
           "\",\"refreshToken\":\"" + refresh_of(grant) + "\",\"expiresAt\":" +
           std::to_string(static_cast<long long>(obtained + kLifeMs)) +
           ",\"scopes\":[\"user:inference\",\"user:profile\"],\"subscriptionType\":\"max\"},\"obtainedAt\":" +
           std::to_string(static_cast<long long>(obtained)) + extra + "}";
}

// The token endpoint.
class Provider {
public:
    enum class Mood { grant, busy, lost, garbage };
    Mood mood = Mood::grant;
    std::set<int> live{1};
    int minted = 1;
    int requests = 0;
    enum class Said { grant, dead, busy };
    Said said = Said::grant;  // to the last request, whether or not its answer arrived
    std::string last_body;

    // The whole HTTP answer to the request `sent`; empty: the connection drops.
    std::string answer(const std::string& sent) {
        ++requests;
        const std::size_t at = sent.find("\r\n\r\n");
        last_body = at == std::string::npos ? std::string() : sent.substr(at + 4);
        const std::string marker = "made-up-refresh-token-number-";
        const std::size_t t = last_body.find(marker);
        const int grant = t == std::string::npos ? 0 : std::atoi(last_body.c_str() + t + marker.size());
        said = Said::busy;
        if (mood == Mood::busy) return fake::ok_response("{\"error\":\"rate_limited\"}", "429 Too Many Requests");
        if (live.count(grant) == 0) {
            said = Said::dead;
            live.clear();
            if (mood == Mood::lost) return {};
            return fake::ok_response("{\"error\":\"invalid_grant\"}", "400 Bad Request");
        }
        said = Said::grant;
        live.erase(grant);
        live.insert(++minted);
        if (mood == Mood::lost) return {};
        if (mood == Mood::garbage) return fake::ok_response("{\"token_type\":\"Bearer\"}");
        return fake::ok_response("{\"token_type\":\"Bearer\",\"access_token\":\"" + access_of(minted) +
                                 "\",\"expires_in\":28800,\"refresh_token\":\"" + refresh_of(minted) +
                                 "\",\"scope\":\"user:inference user:profile\"}");
    }
};

// The backend: what the client wrote goes to the provider at its first read of each connection.
struct Wire {
    fake::Backend backend;
    Provider provider;
    std::function<void()> on_answered;  // the provider has taken the request (and may throw: the server ends here)
    bool asked = false;

    Wire() {
        backend.script.on_op = [this](const char* op) {
            if (std::string(op) == "connect") {
                asked = false;
                backend.sent.wipe();
            }
            if (std::string(op) == "read" && !asked) {
                asked = true;
                backend.script.response = provider.answer(backend.sent.str());
                if (on_answered) on_answered();
            }
        };
    }
};

// A vault under `root` with the seats server, emma and otto.
struct Vault {
    std::string root;
    explicit Vault(std::string where) : root(std::move(where)) {
        fs::remove_all(root);
        fs::create_directories(fs::path(root).parent_path());
        vault::VaultStore store(root);
        ok = store.load().ok();
        for (const char* seat : {"server", "emma", "otto"}) {
            vault::PqIdentity id;
            ok = ok && store.create_seat_identity(seat, seat, vault::parse_owner("person"), id, false,
                                                  std::string(seat) == "server").ok();
        }
    }
    bool ok = false;

    engine::VaultClaudeSignInStore::Where where(const std::string& account = "work") const {
        return {root, nullptr, {}, account, engine::claude_sign_in_seats({"emma"})};
    }
    bool put(const std::string& seat, const std::string& name, const std::string& value) const {
        vault::VaultStore store(root);
        vault::PqIdentity id;
        return store.load().ok() && store.load_local_identity(seat, id).ok() &&
               store.accept_secret(seat, name, vault::SecretBytes(std::string_view(value)), id).ok();
    }
    // What the vault holds, opened afresh as another server would; "" for nothing.
    std::string get(const std::string& seat, const std::string& name) const {
        vault::VaultStore store(root);
        vault::PqIdentity id;
        vault::SecretBytes out;
        if (!store.load(false).ok() || !store.load_local_identity(seat, id).ok()) return "?";
        if (!store.unwrap_secret({}, seat, name, id, out).ok()) return {};
        return std::string(out.view_utf8());
    }
    std::string lock_path(const std::string& account = "work") const {
        return root + "/renewals/" + engine::verified_claude_secret_name(account) + ".lock";
    }
    bool locked(const std::string& account = "work") const {
        if (!fs::exists(lock_path(account))) return false;
        vault::fs::SlotLock probe;
        return vault::fs::SlotLock::acquire(lock_path(account), probe).code == vault::ErrorCode::lock_busy;
    }
};

}  // namespace renewal_rig
