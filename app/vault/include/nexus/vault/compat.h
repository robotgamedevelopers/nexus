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

// Decrypts a classic age v1 encrypted buffer (`-> X25519` + HKDF-SHA256 + ChaCha20-Poly1305 + HMAC header +
// age STREAM payload) given a classic `AGE-SECRET-KEY-1...` identity (used ONLY for read-only migration into PQ vault).
Status decrypt_age_v1_classic(std::string_view age_bytes, std::string_view age_secret_key, SecretBytes& plaintext_out);

// Reads a SOPS YAML or JSON document (`ENC[AES256_GCM,...]` fields + `sops.age` X25519 stanza + `sops.mac` check
// using SHA-512 over concatenated values with `lastmodified` AAD) using the classic `AGE-SECRET-KEY-1...` identity.
Status import_sops_classic(std::string_view sops_doc, std::string_view age_secret_key,
                           std::map<std::string, SecretBytes>& entries_out);

// Parses legacy key-value JSON object (`{"NAME": "value"}`) or line-oriented `NAME: value` / `NAME=value` text.
Status parse_legacy_kv_bundle(std::string_view text, std::map<std::string, SecretBytes>& entries_out);

// Migrates an imported map of legacy secret entries into `seat`'s PQ-only NXVAULT2 vault (`ReceivedNeverDropped`).
Status migrate_entries_to_pq_vault(VaultStore& vault, std::string_view seat, const PqIdentity& seat_key,
                                   const std::map<std::string, SecretBytes>& entries,
                                   std::size_t* imported_count = nullptr,
                                   std::vector<std::string>* skipped_names = nullptr);

} // namespace nexus::app::vault::compat
