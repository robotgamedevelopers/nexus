// Thin delegating wrapper over core/crypto/pq_sign.h (single canonical ML-DSA-65 / Ed25519 / SHA-2 / SHAKE
// implementation across nexus; fixes fable-whole.md M16).
#include "pq_sign.h"

#include "crypto/pq_sign.h"

namespace nexus::app::drivers {

namespace {

Status from_core_status(const nexus::core::platform::Status& st) {
    if (st.ok()) return Status::ok();
    return Status::refused(st.what);
}

} // namespace

Bytes sha256(ByteSpan data) {
    return nexus::core::crypto::sha256(data.data(), data.size());
}

std::string sha256_hex(ByteSpan data) {
    return nexus::core::crypto::sha256_hex(data.data(), data.size());
}

Bytes sha512(ByteSpan data) {
    return nexus::core::crypto::sha512(data.data(), data.size());
}

Bytes shake128(ByteSpan data, std::size_t out_len) {
    return nexus::core::crypto::shake128(data.data(), data.size(), out_len);
}

Bytes shake256(ByteSpan data, std::size_t out_len) {
    return nexus::core::crypto::shake256(data.data(), data.size(), out_len);
}

std::string bytes_to_hex(ByteSpan data) {
    return nexus::core::crypto::bytes_to_hex(data.data(), data.size());
}

bool hex_to_bytes(std::string_view hex, Bytes& out) {
    return nexus::core::crypto::hex_to_bytes(hex, out);
}

void ed25519_keypair_from_seed(const std::array<std::uint8_t, kEd25519SeedBytes>& seed,
                               std::array<std::uint8_t, kEd25519PublicKeyBytes>& pk,
                               std::array<std::uint8_t, kEd25519SecretKeyBytes>& sk) {
    nexus::core::crypto::ed25519_keypair_from_seed(seed, pk, sk);
}

Bytes ed25519_sign(ByteSpan msg, const std::array<std::uint8_t, kEd25519SecretKeyBytes>& sk) {
    return nexus::core::crypto::ed25519_sign(msg.data(), msg.size(), sk);
}

bool ed25519_verify(ByteSpan msg, ByteSpan sig, ByteSpan pk) {
    return nexus::core::crypto::ed25519_verify(msg.data(), msg.size(), sig.data(), sig.size(),
                                               pk.data(), pk.size());
}

Status mldsa65_keypair_from_seed(const std::array<std::uint8_t, kMlDsa65SeedBytes>& xi,
                                 Bytes& pk_out, Bytes& sk_out) {
    return from_core_status(nexus::core::crypto::mldsa65_keypair_from_seed(xi, pk_out, sk_out));
}

Status mldsa65_sign(ByteSpan msg, ByteSpan sk, Bytes& sig_out) {
    return from_core_status(
        nexus::core::crypto::mldsa65_sign(msg.data(), msg.size(), sk.data(), sk.size(), sig_out));
}

bool mldsa65_verify(ByteSpan msg, ByteSpan sig, ByteSpan pk) {
    return nexus::core::crypto::mldsa65_verify(msg.data(), msg.size(), sig.data(), sig.size(),
                                               pk.data(), pk.size());
}

Bytes build_release_signing_payload(std::string_view harness, std::string_view version,
                                    std::string_view target, ByteSpan binary_sha256_raw) {
    Bytes out;
    auto push_field = [&](std::string_view sv) {
        out.insert(out.end(), reinterpret_cast<const std::uint8_t*>(sv.data()),
                   reinterpret_cast<const std::uint8_t*>(sv.data()) + sv.size());
        out.push_back(0x00u);
    };
    push_field("nexus-harness-v1");
    push_field(harness);
    push_field(version);
    push_field(target);
    out.insert(out.end(), binary_sha256_raw.begin(), binary_sha256_raw.end());
    return out;
}

Status sign_release_manifest(std::string_view harness, std::string_view version, std::string_view target,
                             ByteSpan binary_bytes,
                             const std::array<std::uint8_t, kEd25519SecretKeyBytes>& ed_sk,
                             ByteSpan mldsa_sk, SignedReleaseManifest& out) {
    if (harness.empty() || version.empty() || target.empty()) {
        return Status::refused("release manifest requires harness, version, and target");
    }
    const Bytes digest = sha256(binary_bytes);
    const Bytes payload = build_release_signing_payload(harness, version, target, ByteSpan(digest));

    out.harness = std::string(harness);
    out.version = std::string(version);
    out.target = std::string(target);
    out.sha256_hex = bytes_to_hex(ByteSpan(digest));
    out.ed25519_sig = ed25519_sign(ByteSpan(payload), ed_sk);
    return mldsa65_sign(ByteSpan(payload), mldsa_sk, out.mldsa65_sig);
}

Status verify_hybrid_release(const SignedReleaseManifest& manifest, ByteSpan binary_bytes,
                             const HybridTrustedKeys& keys) {
    if (manifest.harness.empty() || manifest.version.empty() || manifest.target.empty()) {
        return Status::refused("unsigned/incomplete release manifest");
    }
    if (keys.ed25519_pk.size() != kEd25519PublicKeyBytes ||
        keys.mldsa65_pk.size() != kMlDsa65PublicKeyBytes) {
        return Status::refused("trusted release keys incomplete (requires both Ed25519 and ML-DSA-65 public keys)");
    }
    if (manifest.ed25519_sig.size() != kEd25519SignatureBytes) {
        return Status::refused("missing or malformed classic Ed25519 signature");
    }
    if (manifest.mldsa65_sig.size() != kMlDsa65SignatureBytes) {
        return Status::refused("missing or malformed post-quantum ML-DSA-65 signature (classic-only refused)");
    }

    Bytes expected_sha;
    if (!hex_to_bytes(manifest.sha256_hex, expected_sha) || expected_sha.size() != kSha256Bytes) {
        return Status::refused("malformed manifest SHA-256 digest");
    }
    const Bytes actual_sha = sha256(binary_bytes);
    if (actual_sha != expected_sha) {
        return Status::refused("vendor CLI binary SHA-256 mismatch (expected " + manifest.sha256_hex +
                               ", got " + bytes_to_hex(ByteSpan(actual_sha)) + ")");
    }

    const Bytes payload = build_release_signing_payload(manifest.harness, manifest.version,
                                                        manifest.target, ByteSpan(actual_sha));
    if (!ed25519_verify(ByteSpan(payload), ByteSpan(manifest.ed25519_sig), ByteSpan(keys.ed25519_pk))) {
        return Status::refused("vendor CLI classic Ed25519 signature verification failed");
    }
    if (!mldsa65_verify(ByteSpan(payload), ByteSpan(manifest.mldsa65_sig), ByteSpan(keys.mldsa65_pk))) {
        return Status::refused("vendor CLI post-quantum ML-DSA-65 signature verification failed");
    }
    return Status::ok();
}

} // namespace nexus::app::drivers
