#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "nexus/vault/crypto.h"
#include "nexus/vault/types.h"

namespace nexus::app::vault {

struct PqPublicKey {
    std::array<std::uint8_t, crypto::kMlKem768EkBytes> mlkem_ek{};
    std::array<std::uint8_t, 32> x25519_pk{};
    std::string bech32;
};

struct PqIdentity {
    SecretBytes seed; // 64 bytes root seed
    std::vector<std::uint8_t> mlkem_ek;
    SecretBytes mlkem_dk;
    std::array<std::uint8_t, 32> x25519_pk{};
    SecretBytes x25519_sk;
    PqPublicKey pub;
};

struct VaultPayload {
    std::uint64_t generation = 1;
    std::map<std::string, SecretBytes> secrets;    // named secrets (API keys, tokens, etc.)
    std::map<std::string, SecretBytes> key_seeds;  // minted PQ hybrid signature key seeds (64B each)
};

// Post-quantum recipient validation: accepts hybrid ML-KEM-768+X25519 recipients (`nxpq1...` or validated
// `age1pq1...`), refusing classical-only (`age1...`, `ssh-ed25519`, `ssh-rsa`, `ecdsa-*`) or malformed keys loudly.
Status validate_pq_recipient(std::string_view recipient, PqPublicKey* out = nullptr,
                             std::string_view context_seat = {});

// Refuses empty lists, duplicate recipients, classical-only recipients, and mixed PQ+classical recipient lists.
Status validate_pq_recipients(const std::vector<std::string>& recipients, std::vector<PqPublicKey>* out = nullptr,
                              std::string_view context_seat = {});

bool is_valid_secret_name(std::string_view name);
bool is_valid_seat_name(std::string_view name);

Status generate_pq_identity(PqIdentity& out, std::string_view hrp = "nxpq");
Status identity_from_seed(const std::uint8_t seed[64], PqIdentity& out, std::string_view hrp = "nxpq");
std::string encode_private_identity(const PqIdentity& id);
Status decode_private_identity(std::string_view text, PqIdentity& out);

// Seals payload exclusively to PQ recipients using hybrid ML-KEM-768 + X25519 + 256-bit ChaCha20-Poly1305.
// symmetric_bits MUST be 256 (128-bit or other sizes are refused loudly per post-quantum policy).
Status seal_vault_v2(std::string_view seat, const std::vector<PqPublicKey>& recipients,
                     const VaultPayload& payload, std::vector<std::uint8_t>& blob_out,
                     std::size_t symmetric_bits = 256);

// Opens NXVAULT2 envelope, validating format, PQ-only recipient constraints, exact seat AAD binding,
// header/payload generation equality, optional monotonic rollback pin (`min_generation`), and
// authenticated ciphertext before returning decrypted entries (security.md M8).
Status open_vault_v2(const std::vector<std::uint8_t>& blob, std::string_view expected_seat,
                     const PqIdentity& identity, VaultPayload& out,
                     std::vector<std::string>* recipients_out = nullptr,
                     std::uint64_t min_generation = 0);

// Reads unauthenticated header metadata (seat and recipients) without decryption, verifying structural PQ integrity.
Status inspect_vault_v2_header(const std::vector<std::uint8_t>& blob, std::string& seat_out,
                               std::uint64_t& generation_out, std::vector<std::string>& recipients_out);

} // namespace nexus::app::vault
