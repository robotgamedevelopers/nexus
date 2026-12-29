#pragma once

#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "nexus/vault/types.h"
#include "nexus/vault/vault.h"

namespace nexus::app::vault::compat {

// Decodes a plaintext 0600 v1 nexus accounts/<slot>/<what> secret file (single-line printable ASCII token,
// checking symlink/ownership/mode hygiene).
Status read_legacy_account_file(const std::string& path, std::string_view secret_name,
                                std::map<std::string, SecretBytes>& entries_out);

// Decrypts an age v1 encrypted buffer (a recipient stanza, HMAC header, HKDF-SHA256, age STREAM payload of
// ChaCha20-Poly1305), used ONLY for the read-only migration into the PQ vault. The identity is one of the two v1's tools
// make (filippo.io/age 1.3): post-quantum, `AGE-SECRET-KEY-PQ-1...`, opening a `-> mlkem768x25519` stanza (RFC 9180 HPKE
// base mode, KEM MLKEM768-X25519 0x647a, HKDF-SHA256, ChaCha20-Poly1305, info "age-encryption.org/mlkem768x25519"), or
// classic, `AGE-SECRET-KEY-1...`, opening a `-> X25519` one. auth_failed: no stanza is this identity's.
Status decrypt_age_v1(std::string_view age_bytes, std::string_view age_secret_key, SecretBytes& plaintext_out);

// The identities of an age key file (age-keygen's: `#` comment lines and one identity a line), views into `key_file`.
std::vector<std::string_view> age_identities_of(const SecretBytes& key_file);

// Reads a SOPS YAML or JSON document (`ENC[AES256_GCM,...]` fields, the data key sealed to each `sops.age` recipient in an
// armored block of its own, and the `sops.mac` check using SHA-512 over concatenated values with `lastmodified` AAD), with
// one age identity: the first block it opens gives the data key. auth_failed: none is this identity's.
Status import_sops(std::string_view sops_doc, std::string_view age_secret_key,
                           std::map<std::string, SecretBytes>& entries_out);

// Parses legacy key-value JSON object (`{"NAME": "value"}`) or line-oriented `NAME: value` / `NAME=value` text.
Status parse_legacy_kv_bundle(std::string_view text, std::map<std::string, SecretBytes>& entries_out);

// Migrates an imported map of legacy secret entries into `seat`'s PQ-only NXVAULT2 vault (`ReceivedNeverDropped`).
Status migrate_entries_to_pq_vault(VaultStore& vault, std::string_view seat, const PqIdentity& seat_key,
                                   const std::map<std::string, SecretBytes>& entries, std::size_t* imported_count = nullptr);

} // namespace nexus::app::vault::compat
