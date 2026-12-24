#pragma once

// Seat keys wrapped under a key held outside the state directory (roadmap t-sp-later-vault).
//
// A seat's private key (<vault>/keys/<seat>.nxkey) is stored only wrapped: sealed with ChaCha20-Poly1305 under a
// 256-bit wrapping key that is never written inside the state directory. The wrapping key lives in a WrapKeyStore:
// by default a 0600 file in a 0700 directory beside, never inside, the state directory (on every platform, as v1's
// seat keys are 0600 files outside its state); the macOS login keychain only when asked for
// (src/wrap_keychain_apple.cpp). Reading the state directory alone (a backup, a misplaced grant) gives no seat key.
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
#include <memory>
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
    // Makes an item already there durable, its name included: called before the vault's marker names it for good, since
    // an earlier try may have stopped between adding it and that. False, with why, if it could not.
    virtual bool settle(std::string_view id, std::string& why) {
        (void)id;
        (void)why;
        return true;
    }
    // Where the item for id is, for messages (never the key).
    virtual std::string where(std::string_view id) const = 0;
    // The directory that holds the keys, for the wall floors to keep from every walled program; empty when the
    // store is not a directory (the keychain).
    virtual std::string directory() const { return {}; }
};

// A wrapping key in a file <dir>/<id>.key (0600) in its own directory (0700), written durably.
class FileWrapKeyStore final : public WrapKeyStore {
public:
    explicit FileWrapKeyStore(std::string dir) : dir_(std::move(dir)) {}
    WrapRead read(std::string_view id, SecretBytes& key_out, std::string& why) override;
    bool add(std::string_view id, const SecretBytes& key, std::string& why) override;
    bool settle(std::string_view id, std::string& why) override;
    std::string where(std::string_view id) const override;
    std::string directory() const override { return dir_; }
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

// Pure; the server's own inputs are read by server_wrap_location below.
// env_wrap_mode: NEXUS_VAULT_WRAP: empty or "file" for a file store; "keychain" for the macOS login keychain (apple
// must be true; refused elsewhere, and refused with NEXUS_VAULT_WRAP_DIR set, which names a file store).
// env_wrap_dir: NEXUS_VAULT_WRAP_DIR, if set: the file store's directory.
// Otherwise the file store is in the sibling directory <state_dir>-vault-wrap (for ~/.nexus: ~/.nexus-vault-wrap).
// The file store is the default on macOS too, never the keychain by itself: a keychain item's access list trusts
// the code signature that made it, so a build signed ad hoc or by its own key would be asked again on every
// update; a locked keychain or a session with no screen would stop the server from starting; and a session whose
// keychain search list lacks the login keychain would not find the item, make a new key elsewhere at the first
// migration, and leave the person's own session refused for good. Against the threat here (reading the state
// directory) the file beside it protects as much; the keychain adds only a guard against unwalled programs of the
// same user.
// Refused: a relative path, an unknown mode, a file store directory inside the state directory or holding it, or one
// under a system root that every walled program on Linux may read.
Status resolve_wrap_location(std::string_view state_dir, std::string_view env_wrap_dir,
                             std::string_view env_wrap_mode, bool apple, WrapLocation& out);

// resolve_wrap_location with this process's NEXUS_VAULT_WRAP_DIR and NEXUS_VAULT_WRAP, its refusals checked again on
// the paths with their links resolved.
Status server_wrap_location(std::string_view state_dir, WrapLocation& out);

// The server's store when it is a file store (the default), for code that links no platform key store (the v1
// handover): refused, saying so, when NEXUS_VAULT_WRAP asks for the keychain, so a caller that cannot reach the
// keychain never wraps the vault under a different key. make_server_wrap_key_store (wrap_platform.h) makes either.
Status make_file_server_wrap_key_store(std::string_view state_dir, std::shared_ptr<WrapKeyStore>& out);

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
