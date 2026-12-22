#pragma once

// Seat keys wrapped under a key held outside the state directory (roadmap t-sp-later-vault).
//
// A seat's private key (<vault>/keys/<seat>.nxkey) is stored only wrapped: sealed with ChaCha20-Poly1305 under a
// 256-bit wrapping key that is never written inside the state directory. The wrapping key lives in a WrapKeyStore:
// the macOS login keychain for the installed server (src/wrap_keychain_apple.cpp), or a 0600 file in a 0700
// directory beside, never inside, the state directory. Reading the state directory alone (a backup, a misplaced
// grant) gives no seat key.
//
// The vault records which wrapping key it uses in <vault>/wrap.nvmeta: its id and a check value (an HMAC under the
// key, which says nothing of the key). One open pass (VaultStore::load) takes the vault from no marker to every seat
// key wrapped, each step durable on its own (models/VaultWrap.tla):
//   absent  -> marker pending(id)
//   pending -> the store's key for id, else a new key added (a store never writes over an item) -> marker active
//   active  -> the store's key must match the check, else the open is REFUSED: a missing or wrong wrapping key is
//              never replaced by a new one, which would lose every seat key wrapped under the old one
//           -> each plaintext seat key file is wrapped in place (the migration of existing vaults)

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "nexus/vault/types.h"

namespace nexus::app::vault {

inline constexpr std::size_t kWrapKeyBytes = 32;
inline constexpr std::size_t kWrapIdBytes = 16;

enum class WrapRead { found, missing, failed };

// Where wrapping keys are kept, outside the state directory. One item per id; an item is never written over.
class WrapKeyStore {
public:
    virtual ~WrapKeyStore() = default;
    // found with the key; missing if there is no item for id; failed, with why, for anything else (locked, denied,
    // unreadable). A failure is never taken for missing: making a key then would lose the one the vault uses.
    virtual WrapRead read(std::string_view id, SecretBytes& key_out, std::string& why) = 0;
    // Adds the item. False, with why, if it could not, or if an item is already there.
    virtual bool add(std::string_view id, const SecretBytes& key, std::string& why) = 0;
    // Where the item for id is, for messages (never the key).
    virtual std::string where(std::string_view id) const = 0;
};

// A wrapping key in a file <dir>/<id>.key (0600) in its own directory (0700), written durably.
class FileWrapKeyStore final : public WrapKeyStore {
public:
    explicit FileWrapKeyStore(std::string dir) : dir_(std::move(dir)) {}
    WrapRead read(std::string_view id, SecretBytes& key_out, std::string& why) override;
    bool add(std::string_view id, const SecretBytes& key, std::string& why) override;
    std::string where(std::string_view id) const override;
    const std::string& dir() const noexcept { return dir_; }

private:
    std::string dir_;
};

// Where a server's wrapping key is kept, decided from its state directory and environment (pure; no I/O).
struct WrapLocation {
    enum class Kind { keychain, file };
    Kind kind = Kind::file;
    std::string dir; // Kind::file: the directory
};

// env_wrap_dir: NEXUS_VAULT_WRAP_DIR, if set: a file store there (any platform; a development build signed ad hoc
// uses it so the keychain is never asked by a build it does not know).
// Otherwise, on macOS (apple = true), the login keychain when state_dir is the login user's own ~/.nexus (login_home
// from the user database, never $HOME), which is the installed server; a server on any other state directory (a
// test's, a second install's) never touches the person's keychain.
// Otherwise a file store in the sibling directory <state_dir>-vault-wrap (for ~/.nexus: ~/.nexus-vault-wrap).
// Refused: a relative path, or a file store directory inside the state directory or holding it.
Status resolve_wrap_location(std::string_view state_dir, std::string_view env_wrap_dir, std::string_view login_home,
                             bool apple, WrapLocation& out);

// The marker's id for a new wrapping key (hex of kWrapIdBytes random bytes), a new key, and its check value.
Status new_wrap_id(std::string& id_out);
Status new_wrap_key(SecretBytes& key_out);
std::string wrap_key_check(const SecretBytes& key);

// A seat key file's bytes sealed under the wrapping key, bound to the seat and the key's id; and back.
inline constexpr std::string_view kWrappedSeatKeyMagic = "NXKWRAP1";
bool is_wrapped_seat_key(const SecretBytes& file_bytes) noexcept;
Status seal_seat_key(std::string_view seat, std::string_view id, const SecretBytes& wrap_key,
                     std::string_view plain_key_file, std::vector<std::uint8_t>& out);
Status open_seat_key(std::string_view seat, std::string_view id, const SecretBytes& wrap_key,
                     const SecretBytes& file_bytes, SecretBytes& plain_out);
// The id a wrapped seat key file names (empty if it is not one).
std::string wrapped_seat_key_id(const SecretBytes& file_bytes);

// The marker file <vault>/wrap.nvmeta.
struct WrapMarker {
    enum class State { absent, pending, active };
    State state = State::absent;
    std::string id;
    std::string check; // active only
};
Status read_wrap_marker(const std::string& vault_root, WrapMarker& out);
Status write_wrap_marker(const std::string& vault_root, const WrapMarker& marker);
std::string wrap_marker_path(const std::string& vault_root);

} // namespace nexus::app::vault
