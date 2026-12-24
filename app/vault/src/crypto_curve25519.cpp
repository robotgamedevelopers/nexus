// X25519 and Ed25519 are core/crypto's (Monocypher), the one copy in nexus; the vault keeps no curve arithmetic of
// its own (app/cmake/check_no_own_crypto.cmake). Ed25519 verification is core's, which also refuses non-canonical
// point encodings.
#include "nexus/vault/crypto.h"

#include "crypto/pq_sign.h"

#include <array>
#include <cstring>

namespace nexus::app::vault::crypto {

namespace core_crypto = ::nexus::core::crypto;

bool x25519_public_key(const std::uint8_t sk[32], std::uint8_t pk_out[32]) {
    if (!sk || !pk_out) return false;
    core_crypto::x25519_public_key(sk, pk_out);
    return true;
}

bool x25519(const std::uint8_t sk[32], const std::uint8_t pk[32], std::uint8_t ss_out[32]) {
    if (!sk || !pk || !ss_out) return false;
    return core_crypto::x25519(sk, pk, ss_out);
}

void ed25519_public_key(const std::uint8_t seed[32], std::uint8_t pk_out[32]) {
    std::array<std::uint8_t, core_crypto::kEd25519SeedBytes> s{};
    std::memcpy(s.data(), seed, s.size());
    std::array<std::uint8_t, core_crypto::kEd25519PublicKeyBytes> pk{};
    std::array<std::uint8_t, core_crypto::kEd25519SecretKeyBytes> sk{};
    core_crypto::ed25519_keypair_from_seed(s, pk, sk);
    std::memcpy(pk_out, pk.data(), pk.size());
    wipe_memory(s.data(), s.size());
    wipe_memory(sk.data(), sk.size());
}

void ed25519_sign(const std::uint8_t seed[32], const std::uint8_t pk[32],
                  const void* msg, std::size_t msg_len, std::uint8_t sig_out[64]) {
    // The secret key is seed || public key, as RFC 8032 signing hashes the public key the caller gives.
    std::array<std::uint8_t, core_crypto::kEd25519SecretKeyBytes> sk{};
    std::memcpy(sk.data(), seed, 32);
    std::memcpy(sk.data() + 32, pk, 32);
    core_crypto::Bytes sig = core_crypto::ed25519_sign(
        msg_len > 0 ? static_cast<const std::uint8_t*>(msg) : nullptr, msg_len, sk);
    std::memset(sig_out, 0, 64);
    if (sig.size() == 64) std::memcpy(sig_out, sig.data(), 64);
    wipe_memory(sk.data(), sk.size());
}

bool ed25519_verify(const std::uint8_t pk[32], const void* msg, std::size_t msg_len,
                    const std::uint8_t sig[64]) {
    if (!pk || !sig || (msg_len > 0 && !msg)) return false;
    return core_crypto::ed25519_verify(msg_len > 0 ? static_cast<const std::uint8_t*>(msg) : nullptr, msg_len, sig, 64,
                                       pk, 32);
}

std::string sha256_fingerprint(const void* data, std::size_t len) {
    auto d = sha256(data, len);
    return "SHA256:" + base64_encode(d.data(), d.size(), false);
}

std::string format_pq_ssh_public_line(const std::vector<std::uint8_t>& combined_pk, std::string_view comment) {
    std::string out(kHybridSshKeyAlg);
    out.push_back(' ');
    out += base64_encode(combined_pk.data(), combined_pk.size(), true);
    if (!comment.empty()) {
        out.push_back(' ');
        out.append(comment.data(), comment.size());
    }
    return out;
}

} // namespace nexus::app::vault::crypto
