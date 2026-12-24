#pragma once

// The server's wrapping-key store for its vault's seat keys (nexus/vault/wrap.h), in nexus_app_vault_platform: the
// one part of the vault that reaches the operating system's own key store, kept out of nexus_app_vault, which links
// nothing outside the C++ library.

#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "nexus/vault/types.h"
#include "nexus/vault/wrap.h"

namespace nexus::app::vault {

// server_wrap_location (NEXUS_VAULT_WRAP, NEXUS_VAULT_WRAP_DIR): by default a file store beside the state directory;
// the macOS login keychain only with NEXUS_VAULT_WRAP=keychain. Refused, with the reason, when the place is inside
// the state directory or the mode is unknown.
Status make_server_wrap_key_store(std::string_view state_dir, std::shared_ptr<WrapKeyStore>& out);

#if defined(__APPLE__)
// The macOS login keychain, when asked for (NEXUS_VAULT_WRAP=keychain; wrap.h says why it is not the default): one
// generic-password item per wrapping key, service kKeychainWrapService, account the key's id, never synchronized.
// The keychain is allowed here because it is the one macOS store outside the state directory that only the program
// whose signature made the item reads without the person's say-so. Two guards keep it from hurting the server:
// - the keychain file is pinned (the login keychain by its path), never the session's search list, so a session
//   whose list lacks it is refused instead of seeing "not found" and making a second key elsewhere;
// - no dialog is ever shown: a read or add that would need one (a locked keychain, a build the item's access list
//   does not trust) fails, and the vault is not opened, instead of waiting on a prompt nobody may see.
// Never written over: add is SecItemAdd alone, which fails on an item already there.
inline constexpr const char* kKeychainWrapService = "com.robotgamedevelopers.nexus.vault-wrap";

class KeychainWrapKeyStore final : public WrapKeyStore {
public:
    explicit KeychainWrapKeyStore(std::string keychain_path, std::string service = kKeychainWrapService)
        : keychain_path_(std::move(keychain_path)), service_(std::move(service)) {}
    WrapRead read(std::string_view id, SecretBytes& key_out, std::string& why) override;
    bool add(std::string_view id, const SecretBytes& key, std::string& why) override;
    std::string where(std::string_view id) const override;

private:
    std::string keychain_path_;
    std::string service_;
};
#endif

} // namespace nexus::app::vault
