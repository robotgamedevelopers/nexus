#pragma once

#include "status.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace nexus::app::drivers {

inline constexpr std::size_t kSha256Bytes = 32;
inline constexpr std::size_t kSha512Bytes = 64;
inline constexpr std::size_t kEd25519SeedBytes = 32;
inline constexpr std::size_t kEd25519PublicKeyBytes = 32;
inline constexpr std::size_t kEd25519SecretKeyBytes = 64; // seed(32) || pk(32)
inline constexpr std::size_t kEd25519SignatureBytes = 64;

// FIPS 204 ML-DSA-65 exact byte sizes.
inline constexpr std::size_t kMlDsa65SeedBytes = 32;
inline constexpr std::size_t kMlDsa65PublicKeyBytes = 1952;
inline constexpr std::size_t kMlDsa65SecretKeyBytes = 4032;
inline constexpr std::size_t kMlDsa65SignatureBytes = 3309;

Bytes sha256(ByteSpan data);
std::string sha256_hex(ByteSpan data);
Bytes sha512(ByteSpan data);
Bytes shake128(ByteSpan data, std::size_t out_len);
Bytes shake256(ByteSpan data, std::size_t out_len);

// Pure C++17 RFC 8032 Ed25519 (zero libcrypto).
void ed25519_keypair_from_seed(const std::array<std::uint8_t, kEd25519SeedBytes>& seed,
                               std::array<std::uint8_t, kEd25519PublicKeyBytes>& pk,
                               std::array<std::uint8_t, kEd25519SecretKeyBytes>& sk);
Bytes ed25519_sign(ByteSpan msg, const std::array<std::uint8_t, kEd25519SecretKeyBytes>& sk);
bool ed25519_verify(ByteSpan msg, ByteSpan sig, ByteSpan pk);

// Pure C++17 FIPS 204 ML-DSA-65 (zero libcrypto).
Status mldsa65_keypair_from_seed(const std::array<std::uint8_t, kMlDsa65SeedBytes>& xi,
                                 Bytes& pk_out, Bytes& sk_out);
Status mldsa65_sign(ByteSpan msg, ByteSpan sk, Bytes& sig_out);
bool mldsa65_verify(ByteSpan msg, ByteSpan sig, ByteSpan pk);

// Post-quantum hybrid release verification (ML-DSA-65 + Ed25519 + SHA-256).
struct HybridTrustedKeys {
    Bytes ed25519_pk; // 32 bytes
    Bytes mldsa65_pk; // 1952 bytes
};

struct SignedReleaseManifest {
    std::string harness;
    std::string version;
    std::string target;
    std::string sha256_hex;
    Bytes ed25519_sig;
    Bytes mldsa65_sig;
};

Bytes build_release_signing_payload(std::string_view harness, std::string_view version,
                                    std::string_view target, ByteSpan binary_sha256_raw);

Status sign_release_manifest(std::string_view harness, std::string_view version, std::string_view target,
                             ByteSpan binary_bytes,
                             const std::array<std::uint8_t, kEd25519SecretKeyBytes>& ed_sk,
                             ByteSpan mldsa_sk, SignedReleaseManifest& out);

// Refuses unsigned, classic-only, PQ-only, tampered binary hash, or wrong signature.
Status verify_hybrid_release(const SignedReleaseManifest& manifest, ByteSpan binary_bytes,
                             const HybridTrustedKeys& keys);

std::string bytes_to_hex(ByteSpan data);
bool hex_to_bytes(std::string_view hex, Bytes& out);

} // namespace nexus::app::drivers
