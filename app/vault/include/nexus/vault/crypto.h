#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "nexus/vault/types.h"

namespace nexus::app::vault::crypto {

// Constant-time helpers & CSPRNG
bool ct_equal(const void* a, const void* b, std::size_t len) noexcept;
void ct_select(std::uint8_t* out, const std::uint8_t* when_true, const std::uint8_t* when_false,
               std::size_t len, bool cond) noexcept;
bool random_bytes(void* out, std::size_t len);

// Encoding helpers
std::string hex_encode(const void* data, std::size_t len);
bool hex_decode(std::string_view hex, std::vector<std::uint8_t>& out);
std::string base64_encode(const void* data, std::size_t len, bool pad = true);
bool base64_decode(std::string_view b64, std::vector<std::uint8_t>& out);

struct Bech32Decoded {
    std::string hrp;
    std::vector<std::uint8_t> data;
    bool is_bech32m = false;
};
std::string bech32_encode(std::string_view hrp, const std::uint8_t* data, std::size_t len, bool bech32m = false);
bool bech32_decode(std::string_view encoded, Bech32Decoded& out);

// Hash, MAC, KDF, XOF (FIPS 180-4, RFC 5869, FIPS 202)
std::array<std::uint8_t, 32> sha256(const void* data, std::size_t len);
std::array<std::uint8_t, 64> sha512(const void* data, std::size_t len);
std::array<std::uint8_t, 32> hmac_sha256(const void* key, std::size_t key_len, const void* data, std::size_t len);
bool hkdf_sha256(const void* salt, std::size_t salt_len, const void* ikm, std::size_t ikm_len,
                 const void* info, std::size_t info_len, std::uint8_t* out, std::size_t out_len);

std::array<std::uint8_t, 32> sha3_256(const void* data, std::size_t len);
std::array<std::uint8_t, 64> sha3_512(const void* data, std::size_t len);
void shake128(const void* in, std::size_t in_len, std::uint8_t* out, std::size_t out_len);
void shake256(const void* in, std::size_t in_len, std::uint8_t* out, std::size_t out_len);

class Sha512State {
public:
    Sha512State() noexcept;
    ~Sha512State();
    Sha512State(const Sha512State&) = delete;
    Sha512State& operator=(const Sha512State&) = delete;

    void update(const void* data, std::size_t len);
    std::array<std::uint8_t, 64> finish();

private:
    void wipe() noexcept;

    std::array<std::uint64_t, 8> h_{};
    std::array<std::uint8_t, 128> buf_{};
    std::size_t used_ = 0;
    std::uint64_t total_lo_ = 0;
    std::uint64_t total_hi_ = 0;
    bool finished_ = false;
};

class ShakeState {
public:
    explicit ShakeState(std::size_t rate_bytes, std::uint8_t domain_pad);
    ~ShakeState();
    void absorb(const void* data, std::size_t len);
    void finalize();
    void squeeze(std::uint8_t* out, std::size_t len);

private:
    std::array<std::uint64_t, 25> st_{};
    std::array<std::uint8_t, 168> buf_{};
    std::size_t rate_ = 168;
    std::size_t pos_ = 0;
    std::uint8_t pad_ = 0x1F;
    bool finalized_ = false;
};

// Authenticated symmetric encryption: 256-bit keys REQUIRED (32 bytes).
inline constexpr std::size_t kAeadKeyBytes = 32;
inline constexpr std::size_t kChaChaNonceBytes = 12;
inline constexpr std::size_t kTagBytes = 16;

bool chacha20_poly1305_seal(const std::uint8_t key[32], const std::uint8_t nonce[12],
                            const void* aad, std::size_t aad_len,
                            const void* pt, std::size_t pt_len,
                            std::vector<std::uint8_t>& ct_and_tag);

bool chacha20_poly1305_open(const std::uint8_t key[32], const std::uint8_t nonce[12],
                            const void* aad, std::size_t aad_len,
                            const void* ct_and_tag, std::size_t len,
                            SecretBytes& pt_out);

bool aes256_gcm_seal(const std::uint8_t key[32], const void* iv, std::size_t iv_len,
                     const void* aad, std::size_t aad_len,
                     const void* pt, std::size_t pt_len,
                     std::vector<std::uint8_t>& ct, std::array<std::uint8_t, 16>& tag);

bool aes256_gcm_open(const std::uint8_t key[32], const void* iv, std::size_t iv_len,
                     const void* aad, std::size_t aad_len,
                     const void* ct, std::size_t ct_len, const std::uint8_t tag[16],
                     SecretBytes& pt_out);

// X25519 (RFC 7748) & Ed25519 (RFC 8032)
bool x25519_public_key(const std::uint8_t sk[32], std::uint8_t pk_out[32]);
bool x25519(const std::uint8_t sk[32], const std::uint8_t pk[32], std::uint8_t ss_out[32]);

void ed25519_public_key(const std::uint8_t seed[32], std::uint8_t pk_out[32]);
void ed25519_sign(const std::uint8_t seed[32], const std::uint8_t pk[32],
                  const void* msg, std::size_t msg_len, std::uint8_t sig_out[64]);
bool ed25519_verify(const std::uint8_t pk[32], const void* msg, std::size_t msg_len,
                    const std::uint8_t sig[64]);

// FIPS 203 ML-KEM-768
inline constexpr std::size_t kMlKem768EkBytes = 1184;
inline constexpr std::size_t kMlKem768DkBytes = 2400;
inline constexpr std::size_t kMlKem768CtBytes = 1088;
inline constexpr std::size_t kMlKem768SsBytes = 32;

bool mlkem768_keygen_from_seed(const std::uint8_t d[32], const std::uint8_t z[32],
                               std::vector<std::uint8_t>& ek_out, SecretBytes& dk_out);
bool mlkem768_keygen(std::vector<std::uint8_t>& ek_out, SecretBytes& dk_out);
bool mlkem768_encaps_deterministic(const std::uint8_t* ek, std::size_t ek_len, const std::uint8_t m[32],
                                   std::vector<std::uint8_t>& ct_out, SecretBytes& ss_out);
bool mlkem768_encaps(const std::uint8_t* ek, std::size_t ek_len,
                     std::vector<std::uint8_t>& ct_out, SecretBytes& ss_out);
bool mlkem768_decaps(const std::uint8_t* dk, std::size_t dk_len,
                     const std::uint8_t* ct, std::size_t ct_len, SecretBytes& ss_out);
bool mlkem768_validate_ek(const std::uint8_t* ek, std::size_t ek_len);

// FIPS 204 ML-DSA-65
inline constexpr std::size_t kMlDsa65PkBytes = 1952;
inline constexpr std::size_t kMlDsa65SkBytes = 4032;
inline constexpr std::size_t kMlDsa65SigBytes = 3309;

bool mldsa65_keygen_from_seed(const std::uint8_t xi[32],
                              std::vector<std::uint8_t>& pk_out, SecretBytes& sk_out);
bool mldsa65_keygen(std::vector<std::uint8_t>& pk_out, SecretBytes& sk_out);
bool mldsa65_sign_internal(const std::uint8_t* sk, std::size_t sk_len,
                           const void* msg, std::size_t msg_len,
                           const std::uint8_t rnd[32],
                           std::vector<std::uint8_t>& sig_out);
bool mldsa65_sign(const std::uint8_t* sk, std::size_t sk_len,
                  const void* msg, std::size_t msg_len,
                  std::vector<std::uint8_t>& sig_out);
bool mldsa65_verify(const std::uint8_t* pk, std::size_t pk_len,
                    const void* msg, std::size_t msg_len,
                    const std::uint8_t* sig, std::size_t sig_len);

// Post-Quantum Hybrid Signature: ML-DSA-65 + Ed25519
inline constexpr std::size_t kHybridSigPkBytes = kMlDsa65PkBytes + 32;
inline constexpr std::size_t kHybridSigSeedBytes = 64;
inline constexpr std::size_t kHybridSigBytes = kMlDsa65SigBytes + 64;
inline constexpr std::string_view kHybridSshKeyAlg = "ssh-mldsa65-ed25519@nexus.dev";

bool pq_hybrid_sig_keygen_from_seed(const std::uint8_t seed[64],
                                    std::vector<std::uint8_t>& combined_pk_out,
                                    SecretBytes& combined_seed_out);
bool pq_hybrid_sig_sign(const SecretBytes& combined_seed, const void* msg, std::size_t msg_len,
                        std::string_view context, std::vector<std::uint8_t>& combined_sig_out);
bool pq_hybrid_sig_verify(const std::uint8_t* combined_pk, std::size_t pk_len,
                          const void* msg, std::size_t msg_len, std::string_view context,
                          const std::uint8_t* combined_sig, std::size_t sig_len);
std::string format_pq_ssh_public_line(const std::vector<std::uint8_t>& combined_pk, std::string_view comment);
std::string sha256_fingerprint(const void* data, std::size_t len);

} // namespace nexus::app::vault::crypto
