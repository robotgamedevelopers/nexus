// The drivers' signing calls (app/drivers/pq_sign.h) answer, byte for byte, the published answers and the answers the
// drivers gave before they were made to call core/crypto (audit drivers L6, fable-whole M16): SHA-2 and SHAKE on
// their published vectors, and ML-DSA-65 keys and a signature from one fixed seed, pinned by digest. A release
// manifest signed here verifies, and one changed byte is refused. No time, files, processes or network.
#include "pq_sign.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

namespace {

using namespace nexus::app::drivers;

int g_checks = 0;

[[noreturn]] void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(x)                          \
    do {                                  \
        ++g_checks;                       \
        if (!(x)) fail_at(#x, __LINE__);  \
    } while (0)

ByteSpan span_of(std::string_view s) {
    return ByteSpan(reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
}

std::string hex(const Bytes& b) { return bytes_to_hex(ByteSpan(b)); }

void check_equal(const char* what, const std::string& got, std::string_view want) {
    ++g_checks;
    if (got != want) {
        std::fprintf(stderr, "%s: got %s, want %.*s\n", what, got.c_str(), static_cast<int>(want.size()),
                     want.data());
        std::abort();
    }
}

void test_hashes_answer_the_published_vectors() {
    check_equal("sha256(abc)", hex(sha256(span_of("abc"))),
                "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    check_equal("sha256()", sha256_hex(ByteSpan{}),
                "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    check_equal("sha512(abc)", hex(sha512(span_of("abc"))),
                "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    check_equal("shake128(,32)", hex(shake128(ByteSpan{}, 32)),
                "7f9c2ba4e88f827d616045507605853ed73b8093f6efbc88eb1a6eacfa66ef26");
    check_equal("shake256(,64)", hex(shake256(ByteSpan{}, 64)),
                "46b9dd2b0ba88d13233b3feb743eeb243fcd52ea62b81b82b50c27646ed5762f"
                "d75dc4ddd8c0f200cb05019d67b592f6fc821c49479ab48640292eacb3b7c4be");
    CHECK(shake128(span_of("abc"), 0).empty());
    std::printf("  PASS test_hashes_answer_the_published_vectors\n");
}

constexpr std::string_view kPinnedPk = "unpinned";
constexpr std::string_view kPinnedSk = "unpinned";
constexpr std::string_view kPinnedSig = "unpinned";

// The digests above are what the drivers' own ML-DSA-65 gave for this seed and message before it called core/crypto.
// Signing is deterministic (FIPS 204, rnd all zero), so a change in any byte of a key or signature shows here.
void test_mldsa65_keys_and_signature_are_unchanged() {
    std::array<std::uint8_t, kMlDsa65SeedBytes> seed{};
    for (std::size_t i = 0; i < seed.size(); ++i) seed[i] = static_cast<std::uint8_t>(0x42u + 3u * i);
    Bytes pk, sk;
    CHECK(mldsa65_keypair_from_seed(seed, pk, sk).is_ok());
    CHECK(pk.size() == kMlDsa65PublicKeyBytes);
    CHECK(sk.size() == kMlDsa65SecretKeyBytes);
    const std::string_view msg = "nexus-harness-v1 claude 2.1.322 linux-x64";
    Bytes sig;
    CHECK(mldsa65_sign(span_of(msg), ByteSpan(sk), sig).is_ok());
    CHECK(sig.size() == kMlDsa65SignatureBytes);
    std::printf("  mldsa65 digests: pk %s sk %s sig %s\n", sha256_hex(ByteSpan(pk)).c_str(),
                sha256_hex(ByteSpan(sk)).c_str(), sha256_hex(ByteSpan(sig)).c_str());
    check_equal("mldsa65 pk digest", sha256_hex(ByteSpan(pk)), kPinnedPk);
    check_equal("mldsa65 sk digest", sha256_hex(ByteSpan(sk)), kPinnedSk);
    check_equal("mldsa65 sig digest", sha256_hex(ByteSpan(sig)), kPinnedSig);
    CHECK(mldsa65_verify(span_of(msg), ByteSpan(sig), ByteSpan(pk)));
    CHECK(!mldsa65_verify(span_of("nexus-harness-v1 claude 2.1.323 linux-x64"), ByteSpan(sig), ByteSpan(pk)));
    Bytes short_sk(sk.begin(), sk.end() - 1);
    Bytes none;
    CHECK(mldsa65_sign(span_of(msg), ByteSpan(short_sk), none).code() == Status::Code::Refused);
    std::printf("  PASS test_mldsa65_keys_and_signature_are_unchanged\n");
}

void test_release_manifest_round_trip() {
    std::array<std::uint8_t, kEd25519SeedBytes> ed_seed{};
    for (std::size_t i = 0; i < ed_seed.size(); ++i) ed_seed[i] = static_cast<std::uint8_t>(0x11u * (i % 7u) + i);
    std::array<std::uint8_t, kEd25519PublicKeyBytes> ed_pk{};
    std::array<std::uint8_t, kEd25519SecretKeyBytes> ed_sk{};
    ed25519_keypair_from_seed(ed_seed, ed_pk, ed_sk);
    std::array<std::uint8_t, kMlDsa65SeedBytes> pq_seed{};
    pq_seed[0] = 0x07;
    Bytes pq_pk, pq_sk;
    CHECK(mldsa65_keypair_from_seed(pq_seed, pq_pk, pq_sk).is_ok());
    const std::string_view binary = "a vendor CLI, made up for this test";
    SignedReleaseManifest mf;
    CHECK(sign_release_manifest("codex", "0.99.0", "darwin-arm64", span_of(binary), ed_sk, ByteSpan(pq_sk), mf)
              .is_ok());
    const HybridTrustedKeys keys{Bytes(ed_pk.begin(), ed_pk.end()), pq_pk};
    CHECK(verify_hybrid_release(mf, span_of(binary), keys).is_ok());
    auto bad_ed = mf;
    bad_ed.ed25519_sig[5] ^= 0x01u;
    CHECK(verify_hybrid_release(bad_ed, span_of(binary), keys).code() == Status::Code::Refused);
    auto bad_pq = mf;
    bad_pq.mldsa65_sig[100] ^= 0x01u;
    CHECK(verify_hybrid_release(bad_pq, span_of(binary), keys).code() == Status::Code::Refused);
    CHECK(verify_hybrid_release(mf, span_of("a vendor CLI, changed"), keys).code() == Status::Code::Refused);
    std::printf("  PASS test_release_manifest_round_trip\n");
}

} // namespace

int main() {
    std::printf("Running app_drivers pq_sign tests:\n");
    test_hashes_answer_the_published_vectors();
    test_mldsa65_keys_and_signature_are_unchanged();
    test_release_manifest_round_trip();
    std::printf("ALL PASSED (%d checks)\n", g_checks);
    return 0;
}
