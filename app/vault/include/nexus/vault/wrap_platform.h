#pragma once

// The server's wrapping-key store for its vault's seat keys (nexus/vault/wrap.h), in nexus_app_vault_platform: the
// one part of the vault that reaches the operating system's own key store, kept out of nexus_app_vault, which links
// nothing outside the C++ library.

#include <memory>
#include <string_view>

#include "nexus/vault/types.h"
#include "nexus/vault/wrap.h"

namespace nexus::app::vault {

// resolve_wrap_location with this process's NEXUS_VAULT_WRAP_DIR and the login user's home from the user database
// (never $HOME, which a test or a wrapper can set): the macOS login keychain for the installed server, else a file
// store beside the state directory. Refused, with the reason, when the place is inside the state directory.
Status make_server_wrap_key_store(std::string_view state_dir, std::shared_ptr<WrapKeyStore>& out);

#if defined(__APPLE__)
// The macOS login keychain: one generic-password item per wrapping key, service kKeychainWrapService, account the
// key's id, never synchronized. The keychain is used here, not a file, because the person's rule allows it where it
// is needed, and here it is: it is the one store on macOS that is outside the state directory, out of plain file
// backups of the home, and readable only by the program that made the item (its code signature) without the
// person's say-so. Never written over: add is SecItemAdd alone, which fails on an item already there.
inline constexpr const char* kKeychainWrapService = "com.robotgamedevelopers.nexus.vault-wrap";

class KeychainWrapKeyStore final : public WrapKeyStore {
public:
    explicit KeychainWrapKeyStore(std::string service = kKeychainWrapService) : service_(std::move(service)) {}
    WrapRead read(std::string_view id, SecretBytes& key_out, std::string& why) override;
    bool add(std::string_view id, const SecretBytes& key, std::string& why) override;
    std::string where(std::string_view id) const override;

private:
    std::string service_;
};
#endif

} // namespace nexus::app::vault
