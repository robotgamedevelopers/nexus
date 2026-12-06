// nexus core, crypto: self-contained zero-OpenSSL RFC 8032 Ed25519 + FIPS 204 ML-DSA-65 hybrid verification.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "platform/platform.h"

namespace nexus::core::crypto {

using Bytes = std::vector<std::uint8_t>;

inline constexpr std::size_t kSha256Bytes = 32;
inline constexpr std::size_t kSha512Bytes = 64;
inline constexpr std::size_t kEd25519SeedBytes = 32;
inline constexpr std::size_t kEd25519PublicKeyBytes = 32;
inline constexpr std::size_t kEd25519SecretKeyBytes = 64;
inline constexpr std::size_t kEd25519SignatureBytes = 64;

inline constexpr std::size_t kMlDsa65SeedBytes = 32;
inline constexpr std::size_t kMlDsa65PublicKeyBytes = 1952;
inline constexpr std::size_t kMlDsa65SecretKeyBytes = 4032;
inline constexpr std::size_t kMlDsa65SignatureBytes = 3309;
inline constexpr std::size_t kMaxTrustedKeysBytes = std::size_t(256) << 10;

struct TrustedKey {
    std::string id;
    std::array<std::uint8_t, kEd25519PublicKeyBytes> ed25519_pk{};
    Bytes mldsa65_pk;
};

Bytes sha256(const std::uint8_t* data, std::size_t len);
Bytes sha256(std::string_view s);
std::string sha256_hex(const std::uint8_t* data, std::size_t len);
Bytes sha512(const std::uint8_t* data, std::size_t len);
Bytes shake128(const std::uint8_t* data, std::size_t len, std::size_t out_len);
Bytes shake256(const std::uint8_t* data, std::size_t len, std::size_t out_len);

std::string bytes_to_hex(const std::uint8_t* data, std::size_t len);
bool hex_to_bytes(std::string_view hex, Bytes& out);

void ed25519_keypair_from_seed(const std::array<std::uint8_t, kEd25519SeedBytes>& seed,
                               std::array<std::uint8_t, kEd25519PublicKeyBytes>& pk,
                               std::array<std::uint8_t, kEd25519SecretKeyBytes>& sk);
Bytes ed25519_sign(const std::uint8_t* msg, std::size_t msg_len,
                   const std::array<std::uint8_t, kEd25519SecretKeyBytes>& sk);
bool ed25519_verify(const std::uint8_t* msg, std::size_t msg_len,
                    const std::uint8_t* sig, std::size_t sig_len,
                    const std::uint8_t* pk, std::size_t pk_len);

platform::Status mldsa65_keypair_from_seed(const std::array<std::uint8_t, kMlDsa65SeedBytes>& xi,
                                 Bytes& pk_out, Bytes& sk_out);
platform::Status mldsa65_sign(const std::uint8_t* msg, std::size_t msg_len,
                    const std::uint8_t* sk, std::size_t sk_len, Bytes& sig_out);
bool mldsa65_verify(const std::uint8_t* msg, std::size_t msg_len,
                    const std::uint8_t* sig, std::size_t sig_len,
                    const std::uint8_t* pk, std::size_t pk_len);

platform::Status parse_trusted_keys(const std::string& text, const std::string& source, std::vector<TrustedKey>& out);
platform::Status load_trusted_keys(const std::string& root, std::vector<TrustedKey>& out);

Bytes build_app_signing_payload(std::string_view content_hash, std::uint32_t schema_major, std::uint32_t schema_minor,
                                std::uint64_t min_epoch, std::uint64_t cur_epoch,
                                const Bytes& server_sha256, const Bytes& window_sha256);

platform::Status sign_app_signature(std::string_view key_id, const Bytes& payload,
                          const std::array<std::uint8_t, kEd25519SecretKeyBytes>& ed_sk,
                          const Bytes& mldsa_sk, std::string& out_sig);

platform::Status verify_app_signature(const std::vector<TrustedKey>& keys, const Bytes& payload, std::string_view signature);

}  // namespace nexus::core::crypto
