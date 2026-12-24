// ML-DSA-65 (FIPS 204, pure, empty context) is core/crypto's (PQClean), the one copy in nexus; the vault keeps no
// lattice code of its own (app/cmake/check_no_own_crypto.cmake). The hybrid ML-DSA-65 + Ed25519 framing below is the
// vault's own.
#include "nexus/vault/crypto.h"

#include "crypto/pq_sign.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <string_view>
#include <vector>

namespace nexus::app::vault::crypto {

namespace core_crypto = ::nexus::core::crypto;

bool mldsa65_keygen_from_seed(const std::uint8_t xi[32],
                              std::vector<std::uint8_t>& pk_out, SecretBytes& sk_out) {
    if (!xi) return false;
    std::array<std::uint8_t, core_crypto::kMlDsa65SeedBytes> seed{};
    std::memcpy(seed.data(), xi, seed.size());
    core_crypto::Bytes pk, sk;
    const bool ok = core_crypto::mldsa65_keypair_from_seed(seed, pk, sk).ok();
    wipe_memory(seed.data(), seed.size());
    if (!ok || pk.size() != kMlDsa65PkBytes || sk.size() != kMlDsa65SkBytes) {
        wipe_memory(sk.data(), sk.size());
        return false;
    }
    pk_out = std::move(pk);
    sk_out.assign(sk.data(), sk.size());
    wipe_memory(sk.data(), sk.size());
    return true;
}

bool mldsa65_keygen(std::vector<std::uint8_t>& pk_out, SecretBytes& sk_out) {
    SecretBytes xi(32);
    if (!random_bytes(xi.data(), 32)) return false;
    return mldsa65_keygen_from_seed(xi.data(), pk_out, sk_out);
}

bool mldsa65_sign_internal(const std::uint8_t* sk, std::size_t sk_len,
                           const void* msg, std::size_t msg_len,
                           const std::uint8_t rnd[32],
                           std::vector<std::uint8_t>& sig_out) {
    if (!sk || sk_len != kMlDsa65SkBytes || !rnd || (msg_len > 0 && !msg)) return false;
    std::array<std::uint8_t, core_crypto::kMlDsa65SeedBytes> r{};
    std::memcpy(r.data(), rnd, r.size());
    core_crypto::Bytes sig;
    const bool ok = core_crypto::mldsa65_sign_with_rnd(msg_len > 0 ? static_cast<const std::uint8_t*>(msg) : nullptr,
                                                       msg_len, sk, sk_len, r, sig).ok();
    wipe_memory(r.data(), r.size());
    if (!ok || sig.size() != kMlDsa65SigBytes) return false;
    sig_out = std::move(sig);
    return true;
}

bool mldsa65_sign(const std::uint8_t* sk, std::size_t sk_len,
                  const void* msg, std::size_t msg_len,
                  std::vector<std::uint8_t>& sig_out) {
    // Hedged (FIPS 204): core draws fresh random bytes for every signature, wipes them, and fails closed without them.
    if (!sk || sk_len != kMlDsa65SkBytes || (msg_len > 0 && !msg)) return false;
    core_crypto::Bytes sig;
    if (!core_crypto::mldsa65_sign_hedged(msg_len > 0 ? static_cast<const std::uint8_t*>(msg) : nullptr, msg_len, sk,
                                          sk_len, sig).ok() ||
        sig.size() != kMlDsa65SigBytes) {
        return false;
    }
    sig_out = std::move(sig);
    return true;
}

bool mldsa65_verify(const std::uint8_t* pk, std::size_t pk_len,
                    const void* msg, std::size_t msg_len,
                    const std::uint8_t* sig, std::size_t sig_len) {
    if (!pk || pk_len != kMlDsa65PkBytes || !sig || sig_len != kMlDsa65SigBytes || (msg_len > 0 && !msg)) {
        return false;
    }
    return core_crypto::mldsa65_verify(msg_len > 0 ? static_cast<const std::uint8_t*>(msg) : nullptr, msg_len, sig,
                                       sig_len, pk, pk_len);
}

namespace {

void build_hybrid_signing_input(std::string_view context, const std::uint8_t* combined_pk,
                                const void* msg, std::size_t msg_len, std::vector<std::uint8_t>& out) {
    static constexpr std::string_view kDom = "NXSIG-MLDSA65-ED25519-V2";
    out.clear();
    out.reserve(kDom.size() + 2 + context.size() + kHybridSigPkBytes + msg_len);
    out.insert(out.end(), kDom.begin(), kDom.end());
    out.push_back(static_cast<std::uint8_t>(context.size() & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((context.size() >> 8) & 0xFFu));
    out.insert(out.end(), context.begin(), context.end());
    out.insert(out.end(), combined_pk, combined_pk + kHybridSigPkBytes);
    if (msg_len > 0 && msg) {
        const auto* pm = static_cast<const std::uint8_t*>(msg);
        out.insert(out.end(), pm, pm + msg_len);
    }
}

} // namespace

bool pq_hybrid_sig_keygen_from_seed(const std::uint8_t seed[64],
                                    std::vector<std::uint8_t>& combined_pk_out,
                                    SecretBytes& combined_seed_out) {
    if (!seed) return false;
    std::vector<std::uint8_t> dsa_pk;
    SecretBytes dsa_sk;
    if (!mldsa65_keygen_from_seed(seed, dsa_pk, dsa_sk)) return false;
    std::uint8_t ed_pk[32]{};
    ed25519_public_key(seed + 32, ed_pk);

    combined_pk_out.resize(kHybridSigPkBytes);
    std::memcpy(combined_pk_out.data(), dsa_pk.data(), kMlDsa65PkBytes);
    std::memcpy(combined_pk_out.data() + kMlDsa65PkBytes, ed_pk, 32);
    combined_seed_out.assign(seed, 64);
    return true;
}

bool pq_hybrid_sig_sign(const SecretBytes& combined_seed, const void* msg, std::size_t msg_len,
                        std::string_view context, std::vector<std::uint8_t>& combined_sig_out) {
    if (combined_seed.size() != kHybridSigSeedBytes) return false;
    std::vector<std::uint8_t> dsa_pk;
    SecretBytes dsa_sk;
    if (!mldsa65_keygen_from_seed(combined_seed.data(), dsa_pk, dsa_sk)) return false;
    std::uint8_t ed_pk[32]{};
    ed25519_public_key(combined_seed.data() + 32, ed_pk);

    std::vector<std::uint8_t> combined_pk(kHybridSigPkBytes);
    std::memcpy(combined_pk.data(), dsa_pk.data(), kMlDsa65PkBytes);
    std::memcpy(combined_pk.data() + kMlDsa65PkBytes, ed_pk, 32);

    std::vector<std::uint8_t> framed;
    build_hybrid_signing_input(context, combined_pk.data(), msg, msg_len, framed);

    std::vector<std::uint8_t> dsa_sig;
    if (!mldsa65_sign(dsa_sk.data(), dsa_sk.size(), framed.data(), framed.size(), dsa_sig)) return false;

    std::uint8_t ed_sig[64]{};
    ed25519_sign(combined_seed.data() + 32, ed_pk, framed.data(), framed.size(), ed_sig);

    combined_sig_out.resize(kHybridSigBytes);
    std::memcpy(combined_sig_out.data(), dsa_sig.data(), kMlDsa65SigBytes);
    std::memcpy(combined_sig_out.data() + kMlDsa65SigBytes, ed_sig, 64);
    return true;
}

bool pq_hybrid_sig_verify(const std::uint8_t* combined_pk, std::size_t pk_len,
                          const void* msg, std::size_t msg_len, std::string_view context,
                          const std::uint8_t* combined_sig, std::size_t sig_len) {
    if (!combined_pk || pk_len != kHybridSigPkBytes || !combined_sig || sig_len != kHybridSigBytes) return false;
    std::vector<std::uint8_t> framed;
    build_hybrid_signing_input(context, combined_pk, msg, msg_len, framed);
    const bool ok_pq = mldsa65_verify(combined_pk, kMlDsa65PkBytes, framed.data(), framed.size(),
                                      combined_sig, kMlDsa65SigBytes);
    const bool ok_ed = ed25519_verify(combined_pk + kMlDsa65PkBytes, framed.data(), framed.size(),
                                      combined_sig + kMlDsa65SigBytes);
    return ok_pq && ok_ed;
}

} // namespace nexus::app::vault::crypto
