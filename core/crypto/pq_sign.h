// nexus core, crypto: self-contained zero-OpenSSL RFC 8032 Ed25519 + FIPS 204 ML-DSA-65 hybrid verification.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "platform/platform.h"

namespace nexus::core::crypto {

using Bytes = std::vector<std::uint8_t>;

inline constexpr std::size_t kSha256Bytes = 32, kSha512Bytes = 64;
inline constexpr std::size_t kEd25519SeedBytes = 32, kEd25519PublicKeyBytes = 32, kEd25519SecretKeyBytes = 64, kEd25519SignatureBytes = 64;
inline constexpr std::size_t kMlDsa65SeedBytes = 32, kMlDsa65PublicKeyBytes = 1952, kMlDsa65SecretKeyBytes = 4032, kMlDsa65SignatureBytes = 3309;
inline constexpr std::size_t kMaxTrustedKeysBytes = std::size_t(256) << 10;

struct TrustedKey {
    std::string id;
    std::array<std::uint8_t, kEd25519PublicKeyBytes> ed25519_pk{};
    Bytes mldsa65_pk;
};

Bytes sha256(const std::uint8_t* data, std::size_t len);
Bytes sha256(std::string_view s);
// HMAC-SHA256 (RFC 2104). Every buffer holding key material is wiped; empty on a null pointer with a length.
Bytes hmac_sha256(const std::uint8_t* key, std::size_t key_len, const std::uint8_t* msg, std::size_t msg_len);
std::string sha256_hex(const std::uint8_t* data, std::size_t len);
// SHA-256 over bytes given in pieces (a file read as a stream, in bounded memory): the digest is sha256() of the
// pieces joined. finish() once; the stream takes no more after it. A piece with no data but a length (nullptr, n > 0)
// spoils the stream: finish() then gives nothing, as sha256() does for the same call.
class Sha256Stream {
public:
    Sha256Stream();
    ~Sha256Stream();
    Sha256Stream(const Sha256Stream&) = delete;
    Sha256Stream& operator=(const Sha256Stream&) = delete;
    void update(const std::uint8_t* data, std::size_t len);
    void update(std::string_view s) { update(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()); }
    Bytes finish();
    std::string finish_hex();

private:
    struct State;
    std::unique_ptr<State> state_;
    bool finished_ = false;
    bool failed_ = false;
};
Bytes sha512(const std::uint8_t* data, std::size_t len);
Bytes shake128(const std::uint8_t* data, std::size_t len, std::size_t out_len);
Bytes shake256(const std::uint8_t* data, std::size_t len, std::size_t out_len);
Bytes sha3_256(const std::uint8_t* data, std::size_t len);
Bytes sha3_512(const std::uint8_t* data, std::size_t len);

// SHAKE128 or SHAKE256 (FIPS 202) absorbed and squeezed in pieces. The first squeeze finalizes; an absorb after it is
// ignored. Squeezes continue the output stream. The sponge state is wiped before it is freed. PQClean allocates the
// state on the heap and exits the process (status 111) if that allocation fails.
class Shake {
public:
    enum class Kind : std::uint8_t { Shake128, Shake256 };
    explicit Shake(Kind kind);
    ~Shake();
    Shake(const Shake&) = delete;
    Shake& operator=(const Shake&) = delete;
    void absorb(const std::uint8_t* data, std::size_t len);
    void squeeze(std::uint8_t* out, std::size_t len);

private:
    Kind kind_;
    std::uint64_t* state_ = nullptr;
    bool finalized_ = false;
};

// X25519 (RFC 7748). x25519 answers false when the shared secret is all zero (a small-order peer key).
inline constexpr std::size_t kX25519Bytes = 32;
void x25519_public_key(const std::uint8_t sk[kX25519Bytes], std::uint8_t pk_out[kX25519Bytes]);
bool x25519(const std::uint8_t sk[kX25519Bytes], const std::uint8_t peer_pk[kX25519Bytes],
            std::uint8_t shared_out[kX25519Bytes]);

std::string bytes_to_hex(const std::uint8_t* data, std::size_t len);
bool hex_to_bytes(std::string_view hex, Bytes& out);
bool valid_key_id(std::string_view id) noexcept;
void wipe_bytes(void* data, std::size_t len) noexcept;
std::string trusted_keys_fingerprint_hex(const std::vector<TrustedKey>& keys);

void ed25519_keypair_from_seed(const std::array<std::uint8_t, kEd25519SeedBytes>& seed,
                               std::array<std::uint8_t, kEd25519PublicKeyBytes>& pk,
                               std::array<std::uint8_t, kEd25519SecretKeyBytes>& sk);
Bytes ed25519_sign(const std::uint8_t* msg, std::size_t msg_len, const std::array<std::uint8_t, kEd25519SecretKeyBytes>& sk);
bool ed25519_verify(const std::uint8_t* msg, std::size_t msg_len, const std::uint8_t* sig, std::size_t sig_len,
                    const std::uint8_t* pk, std::size_t pk_len);

platform::Status mldsa65_keypair_from_seed(const std::array<std::uint8_t, kMlDsa65SeedBytes>& xi, Bytes& pk_out, Bytes& sk_out);
// FIPS 204 deterministic signing (rnd all zero): the same signature every time, for build signatures and vectors.
platform::Status mldsa65_sign_deterministic(const std::uint8_t* msg, std::size_t msg_len,
                    const std::uint8_t* sk, std::size_t sk_len, Bytes& sig_out);
bool mldsa65_verify(const std::uint8_t* msg, std::size_t msg_len, const std::uint8_t* sig, std::size_t sig_len,
                    const std::uint8_t* pk, std::size_t pk_len);
// FIPS 204 hedged signing: 32 fresh bytes from the platform's random source, wiped after use; fails closed when the
// source fails. What a signer that is not reproducing a build should use.
platform::Status mldsa65_sign_hedged(const std::uint8_t* msg, std::size_t msg_len, const std::uint8_t* sk,
                                     std::size_t sk_len, Bytes& sig_out);
// ML-DSA-65 signing with the caller's 32 random bytes (empty context), for vectors and callers that draw their own;
// rnd all zero is mldsa65_sign_deterministic.
platform::Status mldsa65_sign_with_rnd(const std::uint8_t* msg, std::size_t msg_len, const std::uint8_t* sk,
                                       std::size_t sk_len, const std::array<std::uint8_t, kMlDsa65SeedBytes>& rnd,
                                       Bytes& sig_out);

platform::Status parse_trusted_keys(const std::string& text, const std::string& source, std::vector<TrustedKey>& out);
platform::Status load_trusted_keys(const std::string& root, std::vector<TrustedKey>& out);
platform::Status format_trusted_key_from_seeds(const std::string& spec, std::string& out_line);

Bytes build_app_signing_payload(std::string_view content_hash, std::uint32_t schema_major, std::uint32_t schema_minor,
                                std::uint64_t min_epoch, std::uint64_t cur_epoch,
                                const Bytes& server_sha256, const Bytes& window_sha256);

platform::Status sign_app_signature(std::string_view key_id, const Bytes& payload,
                          const std::array<std::uint8_t, kEd25519SecretKeyBytes>& ed_sk, const Bytes& mldsa_sk, std::string& out_sig);

platform::Status verify_app_signature(const std::vector<TrustedKey>& keys, const Bytes& payload, std::string_view signature);

}  // namespace nexus::core::crypto
