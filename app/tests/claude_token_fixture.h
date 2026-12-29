#pragma once

// The engine starts a Claude driver only with its account's login, on a descriptor, from the vault
// (app/engine/claude_token.h); with none it refuses the start, no-credential, as v1 does. A test that starts Claude
// through the engine stores a login for its accounts first, as an owner's sign-in would: this puts a made-up token
// (never a real one) for every account its nexus-config names, accounts.json's and those in ais.json's lists, into the
// server's vault seat, the seat the token search asks after the AI's own. Call it once the config files are written
// and before the engine opens the state directory. The engine finds the server's seat there and keeps it.

#include "app/engine/claude_grant.h"
#include "app/engine/claude_token.h"
#include "app/migration/v1_json.h"
#include "nexus/vault/vault.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace nexus::app::test {

inline std::string claude_fixture_read(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// The made-up login stored for `account`.
inline std::string claude_fixture_token(std::string_view account) {
    return "made-up-fixture-sign-in-for-" + std::string(account) + "-not-real";
}

inline void store_claude_fixture_tokens(const std::filesystem::path& config_dir) {
    std::set<std::string> accounts;
    std::map<std::string, std::string> emails;      // of those that sign in with the renewed login (claude_token.h)
    std::string owner;
    {
        migration::JsonValue doc;
        if (migration::parse_json(claude_fixture_read(config_dir / "accounts.json"), doc).ok() && doc.is_object()) {
            if (const auto* o = doc.find("owner"); o != nullptr && o->is_string()) owner = o->s;
            if (const auto* list = doc.find("accounts"); list != nullptr && list->is_array()) {
                for (const auto& a : list->arr) {
                    const auto* n = a.find("name");
                    if (n == nullptr || !n->is_string()) continue;
                    accounts.insert(n->s);
                    if (const auto* mail = a.find("email"); mail != nullptr && mail->is_string() && !mail->s.empty()) emails[n->s] = mail->s;
                }
            }
        }
    }
    {
        migration::JsonValue doc;
        if (migration::parse_json(claude_fixture_read(config_dir / "ais.json"), doc).ok() && doc.is_object()) {
            const auto* list = doc.find("ais");
            if (list == nullptr) list = doc.find("friends");
            if (list != nullptr && list->is_array()) {
                for (const auto& ai : list->arr) {
                    const auto* accs = ai.find("accounts");
                    if (accs == nullptr || !accs->is_array()) continue;
                    for (const auto& a : accs->arr) {
                        if (a.is_string()) accounts.insert(a.s);
                    }
                }
            }
        }
    }
    vault::VaultStore store((config_dir.parent_path() / "vault").string());
    if (!store.load().ok()) throw std::runtime_error("fixture: cannot load the vault");
    vault::PqIdentity server;
    if (store.find_seat("server") == nullptr) {
        if (!store.create_seat_identity("server", "server", vault::parse_owner(owner), server, false, true).ok()) {
            throw std::runtime_error("fixture: cannot make the server's vault seat");
        }
    } else if (!store.load_local_identity("server", server).ok()) {
        throw std::runtime_error("fixture: cannot load the server's vault seat");
    }
    for (const std::string& account : accounts) {
        if (!store.accept_secret("server", engine::claude_token_secret_name(account),
                                 vault::SecretBytes(claude_fixture_token(account)), server).ok()) {
            throw std::runtime_error("fixture: cannot store a made-up Claude login");
        }
    }
    for (const auto& [account, email] : emails) {
        const std::string record = R"({"version":1,"email":")" + email + R"(","credential":{"accessToken":")" + claude_fixture_token(account) +
                                   R"(","refreshToken":"made-up-fixture-refresh-not-real","expiresAt":4102444800000,"scopes":["user:inference"]}})";
        if (!store.accept_secret("server", engine::verified_claude_secret_name(account),
                                 vault::SecretBytes(std::string_view(record)), server).ok()) {
            throw std::runtime_error("fixture: cannot store a made-up renewed Claude login");
        }
    }
}

} // namespace nexus::app::test
