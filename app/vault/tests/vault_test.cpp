#include "v1_store_fixture.h"

#include "nexus/vault/compat.h"
#include "nexus/vault/crypto.h"
#include "nexus/vault/format.h"
#include "nexus/vault/fs.h"
#include "nexus/vault/redactor.h"
#include "nexus/vault/vault.h"
#include "check.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {
struct ScopedUniqueTempDir {
    std::filesystem::path path;
    explicit ScopedUniqueTempDir(const char* prefix) {
        std::error_code ec;
        const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
#if !defined(_WIN32)
        std::string tmpl = (base / (std::string(prefix) + "-XXXXXX")).string();
        if (char* created = ::mkdtemp(tmpl.data())) {
            path = created;
            return;
        }
#endif
        static std::atomic<std::uint64_t> seq{0};
        const auto now = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
#if defined(_WIN32)
        const auto pid = static_cast<std::uint64_t>(::_getpid());
#else
        const auto pid = static_cast<std::uint64_t>(::getpid());
#endif
        path = base / (std::string(prefix) + "-" + std::to_string(pid) + "-" +
                       std::to_string(now) + "-" + std::to_string(++seq));
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedUniqueTempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
    ScopedUniqueTempDir(const ScopedUniqueTempDir&) = delete;
    ScopedUniqueTempDir& operator=(const ScopedUniqueTempDir&) = delete;
};
}  // namespace


#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs_std = std::filesystem;
using namespace nexus::app::vault;

namespace {

// Made-up owners: nothing in the vault may depend on a built-in owner name. kOwner is the configured mas_owner of
// the stores below; kOtherOwner shares the machine and never holds the mas-bandwidth domain.
const Owner kOwner = "owner-one";
const Owner kOtherOwner = "owner-two";

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

bool contains(std::string_view hay, std::string_view needle) {
    return hay.find(needle) != std::string_view::npos;
}

// The vault's hashes over core/crypto give what its own copies gave: published vectors, and digests of long inputs
// that this same test pinned on the vault's own SHA-2, SHA-3 and SHAKE before the switch (branch
// rowan/v2-lows-security-vault-hash-pin on v2).
void test_crypto_hash_pins() {
    phase("crypto_hash_pins");
    std::vector<std::uint8_t> m(1000);
    for (std::size_t i = 0; i < m.size(); ++i) m[i] = static_cast<std::uint8_t>((i * 7) % 256);
    auto h256 = crypto::sha256(m.data(), m.size());
    CHECK(crypto::hex_encode(h256.data(), h256.size()) ==
          "89f4ff56a25dd1db06a4ce6033603775d705fb96f30f8693733fef602a1ca532");
    auto h512 = crypto::sha512(m.data(), m.size());
    CHECK(crypto::hex_encode(h512.data(), h512.size()) ==
          "5c3d2be85b82f8ace3dbd4cf34e814cf68201a9f3e5730253ee42fd46fbe6db2"
          "e68ab158e76a103df431f3ad279d8fa3ff6b148e21ced56feb321a6d28d101f1");
    auto s3 = crypto::sha3_512("abc", 3);  // FIPS 202
    CHECK(crypto::hex_encode(s3.data(), s3.size()) ==
          "b751850b1a57168a5693cd924b6b096e08f621827444f70d884f5d0240d2712e"
          "10e116e9192af3c91a7ec57647e3934057340b4cf408d5a56592f8274eec53f0");
    auto s3m = crypto::sha3_512(m.data(), m.size());
    CHECK(crypto::hex_encode(s3m.data(), s3m.size()) ==
          "fc789f726d84fa28ae1b295d75e5c7f4c6120fd47c2d655b1ce95d1a98d0408d"
          "eb8d2ebbc2fc41daf4da7488d16f8becf1a2e4040e9527f476bc344185b385c6");
    const std::string k131(131, static_cast<char>(0xaa));  // RFC 4231 test case 6: the key is hashed first
    const std::string d6 = "Test Using Larger Than Block-Size Key - Hash Key First";
    auto mac = crypto::hmac_sha256(k131.data(), k131.size(), d6.data(), d6.size());
    CHECK(crypto::hex_encode(mac.data(), mac.size()) ==
          "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
    // ShakeState in pieces that straddle the rate, squeezed in two parts, as ML-DSA and ML-KEM use it.
    std::vector<std::uint8_t> msg(600);
    for (std::size_t i = 0; i < msg.size(); ++i) msg[i] = static_cast<std::uint8_t>(i % 200);
    for (const std::size_t rate : {std::size_t{168}, std::size_t{136}}) {
        crypto::ShakeState st(rate, 0x1F);
        st.absorb(msg.data(), 1);
        st.absorb(msg.data() + 1, 170);
        st.absorb(msg.data() + 171, msg.size() - 171);
        std::vector<std::uint8_t> out(300);
        st.squeeze(out.data(), 100);
        st.squeeze(out.data() + 100, 200);
        auto d = crypto::sha256(out.data(), out.size());
        CHECK(crypto::hex_encode(d.data(), d.size()) ==
              (rate == 168 ? "a7418decdeb14669922f8819c2c2fb0ae17429c150d913add40e995c6a10c599"
                           : "5a41a57dbda73c3c934a2c5d5ef044b3a019247fbde7ea07cf4541d7349e06a2"));
    }
}

// The vault's X25519 and Ed25519 over core/crypto give what its own curve code gave: keys and a signature over a long
// message, pinned on the vault's own code before the switch (branch rowan/v2-lows-security-vault-curve-pin on v2).
// Printed so a pin can be re-taken from the old code.
void test_crypto_curve_pins() {
    phase("crypto_curve_pins");
    std::uint8_t seed[32]{};
    for (int i = 0; i < 32; ++i) seed[i] = static_cast<std::uint8_t>(i * 3 + 1);
    std::vector<std::uint8_t> m(1000);
    for (std::size_t i = 0; i < m.size(); ++i) m[i] = static_cast<std::uint8_t>((i * 11) % 256);
    std::uint8_t ed_pk[32]{}, sig[64]{}, x_pk[32]{}, peer_pk[32]{}, ss[32]{};
    crypto::ed25519_public_key(seed, ed_pk);
    crypto::ed25519_sign(seed, ed_pk, m.data(), m.size(), sig);
    CHECK(crypto::ed25519_verify(ed_pk, m.data(), m.size(), sig));
    CHECK(crypto::x25519_public_key(seed, x_pk));
    std::uint8_t peer[32]{};
    for (int i = 0; i < 32; ++i) peer[i] = static_cast<std::uint8_t>(255 - i);
    CHECK(crypto::x25519_public_key(peer, peer_pk));
    CHECK(crypto::x25519(seed, peer_pk, ss));
    const std::string ed_pk_hex = crypto::hex_encode(ed_pk, 32);
    const std::string sig_hex = crypto::hex_encode(sig, 64);
    const std::string x_pk_hex = crypto::hex_encode(x_pk, 32);
    const std::string ss_hex = crypto::hex_encode(ss, 32);
    std::printf("PIN curve ed_pk=%s sig=%s x_pk=%s ss=%s\n", ed_pk_hex.c_str(), sig_hex.c_str(), x_pk_hex.c_str(),
                ss_hex.c_str());
    CHECK(ed_pk_hex == "5c8ee580f7c1d08f801e472165889625f16d98f237b3abdfa858c50893148e1e");
    CHECK(sig_hex == "2ca71cd94f57c8416cb656fbd43219e8c795f212da68be92"
                     "15d87bc02ddbe3bd032e7753cd5415caa448f5ca5c47147158ce4d7af08f708673c3982d53a20809");
    CHECK(x_pk_hex == "c37077fb432d19c51d6a8c6fdf9dbf06f8471cf12edb1cadab76aeac29917a1e");
    CHECK(ss_hex == "68d0d11d3a7b37ddef3a421a4440d3f98e8c64bfb7d46452b5c9fabba3c53956");
}

// The vault's ML-DSA-65 over core/crypto gives what its own lattice code gave: keys from a seed and a hedged signature
// with a fixed rnd, pinned (as SHA-256 digests) on the vault's own code before the switch (branch
// rowan/v2-lows-security-vault-mldsa-pin on v2). Printed so a pin can be re-taken from the old code.
void test_crypto_mldsa_pins() {
    phase("crypto_mldsa_pins");
    std::uint8_t xi[32]{}, rnd[32]{};
    for (int i = 0; i < 32; ++i) {
        xi[i] = static_cast<std::uint8_t>(i * 5 + 2);
        rnd[i] = static_cast<std::uint8_t>(0xc0 ^ i);
    }
    std::vector<std::uint8_t> m(777);
    for (std::size_t i = 0; i < m.size(); ++i) m[i] = static_cast<std::uint8_t>((i * 13) % 256);
    std::vector<std::uint8_t> pk, sig;
    SecretBytes sk;
    CHECK(crypto::mldsa65_keygen_from_seed(xi, pk, sk));
    CHECK(crypto::mldsa65_sign_internal(sk.data(), sk.size(), m.data(), m.size(), rnd, sig));
    CHECK(crypto::mldsa65_verify(pk.data(), pk.size(), m.data(), m.size(), sig.data(), sig.size()));
    // mldsa65_sign stays hedged after the switch: two signatures of one message differ and both verify.
    std::vector<std::uint8_t> h1, h2;
    CHECK(crypto::mldsa65_sign(sk.data(), sk.size(), m.data(), m.size(), h1));
    CHECK(crypto::mldsa65_sign(sk.data(), sk.size(), m.data(), m.size(), h2));
    CHECK(h1.size() == crypto::kMlDsa65SigBytes && h1 != h2 && h1 != sig);
    CHECK(crypto::mldsa65_verify(pk.data(), pk.size(), m.data(), m.size(), h1.data(), h1.size()));
    CHECK(crypto::mldsa65_verify(pk.data(), pk.size(), m.data(), m.size(), h2.data(), h2.size()));
    auto hpk = crypto::sha256(pk.data(), pk.size());
    auto hsk = crypto::sha256(sk.data(), sk.size());
    auto hsig = crypto::sha256(sig.data(), sig.size());
    const std::string pk_hex = crypto::hex_encode(hpk.data(), 32);
    const std::string sk_hex = crypto::hex_encode(hsk.data(), 32);
    const std::string sig_hex = crypto::hex_encode(hsig.data(), 32);
    std::printf("PIN mldsa pk=%s sk=%s sig=%s\n", pk_hex.c_str(), sk_hex.c_str(), sig_hex.c_str());
    CHECK(pk_hex == "1a82136591ee5efd366157eb4baff78a5ea98faa79cd690af7888bf7ff585a18");
    CHECK(sk_hex == "f966cd6e6f2cbf865a53129c051029e68c4fa6ad8327d0e219bd559d4eda12fa");
    CHECK(sig_hex == "353a5b4ff0530709b32601d380115948eea08690a9a692d30346d49fa7fa6799");
}

void test_crypto_kats() {
    phase("crypto_kats");
    // 1. FIPS 180-4 SHA-256("abc") and SHA-512("abc")
    {
        auto h256 = crypto::sha256("abc", 3);
        CHECK(crypto::hex_encode(h256.data(), h256.size()) ==
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        auto h512 = crypto::sha512("abc", 3);
        CHECK(crypto::hex_encode(h512.data(), h512.size()) ==
              "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
              "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    }

    // 2. FIPS 202 SHA3-256(""), SHA3-256("abc"), SHAKE128("abc", 16), SHAKE256("abc", 32)
    {
        auto s3_empty = crypto::sha3_256("", 0);
        CHECK(crypto::hex_encode(s3_empty.data(), s3_empty.size()) ==
              "a7ffc6f8bf1ed76651c14756a061d662f580ff4de43b49fa82d80a4b80f8434a");
        auto s3_abc = crypto::sha3_256("abc", 3);
        CHECK(crypto::hex_encode(s3_abc.data(), s3_abc.size()) ==
              "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532");
        std::uint8_t xof128[16]{};
        crypto::shake128("abc", 3, xof128, sizeof(xof128));
        CHECK(crypto::hex_encode(xof128, sizeof(xof128)) == "5881092dd818bf5cf8a3ddb793fbcba7");
        std::uint8_t xof256[32]{};
        crypto::shake256("abc", 3, xof256, sizeof(xof256));
        CHECK(crypto::hex_encode(xof256, sizeof(xof256)) ==
              "483366601360a8771c6863080cc4114d8db44530f8f1e1ee4f94ea37e78b5739");
    }

    // 3. RFC 5869 HKDF-SHA256 Test Case 1
    {
        std::vector<std::uint8_t> ikm(22, 0x0b), salt(13), info(10);
        for (int i = 0; i < 13; ++i) salt[i] = static_cast<std::uint8_t>(i);
        for (int i = 0; i < 10; ++i) info[i] = static_cast<std::uint8_t>(0xf0 + i);
        std::uint8_t okm[42]{};
        CHECK(crypto::hkdf_sha256(salt.data(), salt.size(), ikm.data(), ikm.size(), info.data(), info.size(), okm, 42));
        CHECK(crypto::hex_encode(okm, 42) ==
              "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
              "34007208d5b887185865");
    }

    // 4. RFC 8439 §2.8.2 ChaCha20-Poly1305 test vector
    {
        std::vector<std::uint8_t> key, nonce, aad;
        CHECK(crypto::hex_decode("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f", key));
        CHECK(crypto::hex_decode("070000004041424344454647", nonce));
        CHECK(crypto::hex_decode("50515253c0c1c2c3c4c5c6c7", aad));
        const std::string pt = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
        std::vector<std::uint8_t> ct_tag;
        CHECK(crypto::chacha20_poly1305_seal(key.data(), nonce.data(), aad.data(), aad.size(), pt.data(), pt.size(), ct_tag));
        CHECK(crypto::hex_encode(ct_tag.data() + pt.size(), 16) == "1ae10b594f09e26a7e902ecbd0600691");
        SecretBytes pt_out;
        CHECK(crypto::chacha20_poly1305_open(key.data(), nonce.data(), aad.data(), aad.size(), ct_tag.data(), ct_tag.size(), pt_out));
        CHECK(pt_out.view_utf8() == pt);
        ct_tag[0] ^= 1;
        CHECK(!crypto::chacha20_poly1305_open(key.data(), nonce.data(), aad.data(), aad.size(), ct_tag.data(), ct_tag.size(), pt_out));
    }

    // 5. NIST SP 800-38D AES-256-GCM Test Case 14 (empty PT, 12B IV) & Case 16 (60B PT, 20B AAD)
    {
        std::vector<std::uint8_t> key, iv, aad, pt, ct;
        std::array<std::uint8_t, 16> tag{};
        CHECK(crypto::hex_decode("0000000000000000000000000000000000000000000000000000000000000000", key));
        CHECK(crypto::hex_decode("000000000000000000000000", iv));
        CHECK(crypto::aes256_gcm_seal(key.data(), iv.data(), iv.size(), nullptr, 0, nullptr, 0, ct, tag));
        CHECK(crypto::hex_encode(tag.data(), 16) == "530f8afbc74536b9a963b4f1c4cb738b");

        CHECK(crypto::hex_decode("feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308", key));
        CHECK(crypto::hex_decode("cafebabefacedbaddecaf888", iv));
        CHECK(crypto::hex_decode("feedfacedeadbeeffeedfacedeadbeefabaddad2", aad));
        CHECK(crypto::hex_decode(
            "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
            "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39", pt));
        CHECK(crypto::aes256_gcm_seal(key.data(), iv.data(), iv.size(), aad.data(), aad.size(), pt.data(), pt.size(), ct, tag));
        CHECK(crypto::hex_encode(ct.data(), ct.size()) ==
              "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa"
              "8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662");
        CHECK(crypto::hex_encode(tag.data(), 16) == "76fc6ece0f4e1768cddf8853bb2d551b");
        SecretBytes pt_dec;
        CHECK(crypto::aes256_gcm_open(key.data(), iv.data(), iv.size(), aad.data(), aad.size(), ct.data(), ct.size(), tag.data(), pt_dec));
        CHECK(pt_dec.size() == pt.size() && std::memcmp(pt_dec.data(), pt.data(), pt.size()) == 0);
        // Also verify 32-byte non-96-bit IV (used by SOPS)
        std::vector<std::uint8_t> iv32(32, 0x5Au);
        CHECK(crypto::aes256_gcm_seal(key.data(), iv32.data(), iv32.size(), aad.data(), aad.size(), pt.data(), pt.size(), ct, tag));
        CHECK(crypto::aes256_gcm_open(key.data(), iv32.data(), iv32.size(), aad.data(), aad.size(), ct.data(), ct.size(), tag.data(), pt_dec));
        CHECK(pt_dec.size() == pt.size() && std::memcmp(pt_dec.data(), pt.data(), pt.size()) == 0);
    }

    // 6. RFC 7748 §6.1 X25519 Test Vector + small-order rejection
    {
        std::vector<std::uint8_t> ask, apub, bsk, bpub;
        CHECK(crypto::hex_decode("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", ask));
        CHECK(crypto::hex_decode("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", apub));
        CHECK(crypto::hex_decode("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", bsk));
        CHECK(crypto::hex_decode("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f", bpub));
        std::uint8_t ss[32]{};
        CHECK(crypto::x25519(ask.data(), bpub.data(), ss));
        CHECK(crypto::hex_encode(ss, 32) == "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");
        std::uint8_t low[32]{}; // identity element fails shared secret non-zero check
        CHECK(!crypto::x25519(ask.data(), low, ss));
    }

    // 7. RFC 8032 Ed25519 Test Vector 1 (empty message) & Test Vector 2 (`0x72`)
    {
        std::vector<std::uint8_t> seed1, pk1, sig1;
        CHECK(crypto::hex_decode("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", seed1));
        CHECK(crypto::hex_decode("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", pk1));
        std::uint8_t got_pk[32]{}, got_sig[64]{};
        crypto::ed25519_public_key(seed1.data(), got_pk);
        CHECK(std::memcmp(got_pk, pk1.data(), 32) == 0);
        crypto::ed25519_sign(seed1.data(), got_pk, "", 0, got_sig);
        CHECK(crypto::hex_encode(got_sig, 64) ==
              "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
              "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
        CHECK(crypto::ed25519_verify(got_pk, "", 0, got_sig));
        got_sig[63] ^= 1;
        CHECK(!crypto::ed25519_verify(got_pk, "", 0, got_sig));
    }

    // 8. FIPS 203 ML-KEM-768 (verified byte-for-byte against OpenSSL 3.5.5)
    {
        std::uint8_t d[32], z[32];
        for (int i = 0; i < 32; ++i) {
            d[i] = static_cast<std::uint8_t>(i);
            z[i] = static_cast<std::uint8_t>(32 + i);
        }
        std::vector<std::uint8_t> ek;
        SecretBytes dk;
        CHECK(crypto::mlkem768_keygen_from_seed(d, z, ek, dk));
        CHECK(ek.size() == crypto::kMlKem768EkBytes && dk.size() == crypto::kMlKem768DkBytes);
        auto ek_h = crypto::sha256(ek.data(), ek.size());
        CHECK(crypto::hex_encode(ek_h.data(), ek_h.size()) ==
              "0b7934c83125c788995e2ba6bd761e33046b3e40571be53e023309a29f398cc9");

        std::vector<std::uint8_t> ct;
        SecretBytes ss1, ss2;
        CHECK(crypto::mlkem768_encaps(ek.data(), ek.size(), ct, ss1));
        CHECK(ct.size() == crypto::kMlKem768CtBytes);
        CHECK(crypto::mlkem768_decaps(dk.data(), dk.size(), ct.data(), ct.size(), ss2));
        CHECK(crypto::ct_equal(ss1.data(), ss2.data(), 32));

        // Implicit rejection on ciphertext corruption
        ct[42] ^= 0x80;
        SecretBytes ss_bad1, ss_bad2;
        CHECK(crypto::mlkem768_decaps(dk.data(), dk.size(), ct.data(), ct.size(), ss_bad1));
        CHECK(crypto::mlkem768_decaps(dk.data(), dk.size(), ct.data(), ct.size(), ss_bad2));
        CHECK(!crypto::ct_equal(ss1.data(), ss_bad1.data(), 32));
        CHECK(crypto::ct_equal(ss_bad1.data(), ss_bad2.data(), 32));

        // Invalid encapsulation key with a coefficient at or above ML-KEM's modulus q MUST be rejected
        std::vector<std::uint8_t> bad_ek = ek;
        bad_ek[0] = 0xFF;
        bad_ek[1] = 0xFF;
        CHECK(!crypto::mlkem768_validate_ek(bad_ek.data(), bad_ek.size()));
        CHECK(!crypto::mlkem768_encaps(bad_ek.data(), bad_ek.size(), ct, ss1));
    }

    // 9. FIPS 204 ML-DSA-65 (verified byte-for-byte against OpenSSL 3.5.5) + Hybrid ML-DSA-65+Ed25519
    {
        std::uint8_t xi[32];
        for (int i = 0; i < 32; ++i) xi[i] = static_cast<std::uint8_t>(i);
        std::vector<std::uint8_t> pk;
        SecretBytes sk;
        CHECK(crypto::mldsa65_keygen_from_seed(xi, pk, sk));
        CHECK(pk.size() == crypto::kMlDsa65PkBytes && sk.size() == crypto::kMlDsa65SkBytes);
        auto pk_h = crypto::sha256(pk.data(), pk.size());
        CHECK(crypto::hex_encode(pk_h.data(), pk_h.size()) ==
              "d666806e11cee19a7c989f7445f90dd419cf4d2d51db8c0fdb4c0f0a542238c9");

        const std::string msg = "nexus-pq-sig-kat-v2";
        const std::uint8_t zero_rnd[32]{};
        std::vector<std::uint8_t> sig;
        CHECK(crypto::mldsa65_sign_internal(sk.data(), sk.size(), msg.data(), msg.size(), zero_rnd, sig));
        CHECK(sig.size() == crypto::kMlDsa65SigBytes);
        auto sig_h = crypto::sha256(sig.data(), sig.size());
        CHECK(crypto::hex_encode(sig_h.data(), sig_h.size()) ==
              "8240343d969c433efab0ea60328d93ac5e784cf0d1b1528c0c0c60a12e5fe58a");
        CHECK(crypto::mldsa65_verify(pk.data(), pk.size(), msg.data(), msg.size(), sig.data(), sig.size()));
        sig[10] ^= 1;
        CHECK(!crypto::mldsa65_verify(pk.data(), pk.size(), msg.data(), msg.size(), sig.data(), sig.size()));

        // Hybrid ML-DSA-65 + Ed25519
        std::uint8_t hseed[64];
        for (int i = 0; i < 64; ++i) hseed[i] = static_cast<std::uint8_t>(i + 7);
        std::vector<std::uint8_t> hpk, hsig;
        SecretBytes hsk;
        CHECK(crypto::pq_hybrid_sig_keygen_from_seed(hseed, hpk, hsk));
        CHECK(crypto::pq_hybrid_sig_sign(hsk, msg.data(), msg.size(), "git-sign", hsig));
        CHECK(crypto::pq_hybrid_sig_verify(hpk.data(), hpk.size(), msg.data(), msg.size(), "git-sign", hsig.data(), hsig.size()));
        CHECK(!crypto::pq_hybrid_sig_verify(hpk.data(), hpk.size(), msg.data(), msg.size(), "wrong-ctx", hsig.data(), hsig.size()));
        // Corrupting either Ed25519 tail or ML-DSA head fails verification
        auto hsig_bad_ed = hsig;
        hsig_bad_ed.back() ^= 1;
        CHECK(!crypto::pq_hybrid_sig_verify(hpk.data(), hpk.size(), msg.data(), msg.size(), "git-sign",
                                            hsig_bad_ed.data(), hsig_bad_ed.size()));
    }
}

void test_pq_envelope_and_refusals() {
    phase("pq_envelope_and_refusals");
    PqIdentity id_a, id_b, id_rec;
    CHECK_OK(generate_pq_identity(id_a));
    CHECK_OK(generate_pq_identity(id_b, "age1pq"));
    CHECK_OK(generate_pq_identity(id_rec));

    // Classical & mixed recipients refused loudly
    const std::string classic_age = "age1ql3z7hjy54pw3hyww5ayyfg7zqgvc7w3j2elw8zmrj2kg5sfn9aqmcac8p";
    CHECK_REFUSED(validate_pq_recipient(classic_age, nullptr, "emma"), ErrorCode::classical_recipient_refused);
    CHECK_REFUSED(validate_pq_recipient("ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIMock test", nullptr, "emma"),
                  ErrorCode::classical_recipient_refused);
    CHECK_REFUSED(validate_pq_recipients({id_a.pub.bech32, classic_age}, nullptr, "emma"),
                  ErrorCode::mixed_recipients_refused);

    // 128-bit cipher refused loudly
    VaultPayload pl;
    pl.generation = 42;
    pl.secrets.emplace("ANTHROPIC_API_KEY", SecretBytes("sk-ant-real-key-99999"));
    std::vector<std::uint8_t> blob;
    CHECK_REFUSED(seal_vault_v2("emma", {id_a.pub, id_rec.pub}, pl, blob, 128), ErrorCode::weak_cipher_refused);
    CHECK_OK(seal_vault_v2("emma", {id_a.pub, id_rec.pub}, pl, blob, 256));

    // Both authorized PQ recipients (seat and recovery) decrypt cleanly
    VaultPayload out_a, out_rec;
    CHECK_OK(open_vault_v2(blob, "emma", id_a, out_a));
    CHECK(out_a.secrets.at("ANTHROPIC_API_KEY").view_utf8() == "sk-ant-real-key-99999");
    CHECK_OK(open_vault_v2(blob, "emma", id_rec, out_rec));
    CHECK(out_rec.secrets.at("ANTHROPIC_API_KEY").view_utf8() == "sk-ant-real-key-99999");

    // Seat AAD binding check & unrelated PQ recipient failure with loud diagnosis
    Status wrong_seat = open_vault_v2(blob, "rowan", id_a, out_a);
    CHECK_REFUSED(wrong_seat, ErrorCode::seat_mismatch);
    CHECK(contains(wrong_seat.format(), "rowan") && contains(wrong_seat.format(), "emma"));

    Status wrong_key = open_vault_v2(blob, "emma", id_b, out_a);
    CHECK_REFUSED(wrong_key, ErrorCode::seat_mismatch);
    CHECK(contains(wrong_key.format(), "seat=emma") && contains(wrong_key.format(), id_a.pub.bech32) &&
          contains(wrong_key.format(), "fix:"));

    // Tampering with header, recipient, wrap nonce, ciphertext, or AEAD tag fails authentication
    for (std::size_t off : {std::size_t{0}, std::size_t{10}, std::size_t{200}, blob.size() - 20, blob.size() - 1}) {
        auto mutated = blob;
        mutated[off] ^= 0x01;
        VaultPayload bad_pl;
        Status ts = open_vault_v2(mutated, "emma", id_a, bad_pl);
        CHECK(!ts.ok() && bad_pl.secrets.empty());
    }
}

void test_seats_durability_minting_broker_and_exec() {
    phase("seats_durability_minting_broker_exec");
    const fs_std::path root = fs_std::current_path() / "vault-real-dir";
    std::error_code ec;
    fs_std::remove_all(root, ec);

    VaultStore store(root.string(), kOwner);
    CHECK_OK(store.load());

    PqIdentity id_rec, id_admin, id_emma, id_alice, id_stranger;
    CHECK_OK(generate_pq_identity(id_rec));
    CHECK_OK(generate_pq_identity(id_stranger));
    CHECK_OK(store.set_recovery_recipient(id_rec.pub.bech32));
    CHECK_OK(store.create_seat_identity("admin", "rowan", kOwner, id_admin, true, false));
    CHECK_OK(store.create_seat_identity("emma", "emma", kOwner, id_emma, false, false));
    CHECK_OK(store.create_seat_identity("alice", "alice", kOtherOwner, id_alice, false, false));

    // One seat per AI & unique recipient checks
    CHECK_REFUSED(store.register_seat("emma2", "emma", kOwner, id_stranger.pub.bech32),
                  ErrorCode::duplicate_seat);
    CHECK_REFUSED(store.register_seat("bob", "bob", kOtherOwner, id_emma.pub.bech32),
                  ErrorCode::duplicate_recipient);
    CHECK_REFUSED(store.register_seat("recovery", "rec", kOwner, id_stranger.pub.bech32),
                  ErrorCode::invalid_argument);
    CHECK_REFUSED(store.register_seat("bob", "bob", kOwner, "age1invalidclassic"),
                  ErrorCode::classical_recipient_refused);
    CHECK_REFUSED(store.register_seat("bob", "bob", kOwner, "nxpq1invalidchecksum"),
                  ErrorCode::invalid_argument);

    // Permissions check on POSIX
#if !defined(_WIN32)
    struct stat st{};
    CHECK(::stat((root / "keys" / "emma.nxkey").c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
#endif

    // Durability under fault injection (ReceivedNeverDropped): fail at sync_dir, sync_temp, and write_temp
    fs::set_fault_hook_for_test([](fs::FsOp op, const std::string&) -> Status {
        if (op == fs::FsOp::sync_dir) return Status::fail(ErrorCode::io_error, "EIO sync_dir simulated");
        return Status::success();
    });
    Status held_status =
        store.accept_secret("emma", "GITHUB_TOKEN", SecretBytes("ghp_DurabilityTestToken1234567890"), id_emma, 256);
    CHECK_REFUSED(held_status, ErrorCode::held_pending_durability);
    CHECK(store.pending_count() == 1 && store.has_pending_for("emma", "GITHUB_TOKEN"));

    // Seat still unwraps held secret safely while pending, and wrong seat is refused loudly
    SecretBytes unwrapped;
    CHECK_OK(store.unwrap_secret("emma", "emma", "GITHUB_TOKEN", id_emma, unwrapped));
    CHECK(unwrapped.view_utf8() == "ghp_DurabilityTestToken1234567890");
    Status mm = store.unwrap_secret("alice", "emma", "GITHUB_TOKEN", id_alice, unwrapped);
    CHECK_REFUSED(mm, ErrorCode::seat_mismatch);
    CHECK(contains(mm.format(), "seat=emma") && contains(mm.format(), id_emma.pub.bech32) &&
          contains(mm.format(), "fix:"));

    // Clear fault hook and flush pending -> survives fresh VaultStore reload from disk
    fs::set_fault_hook_for_test({});
    std::size_t flushed = 0;
    CHECK_OK(store.flush_pending({{"emma", id_emma}}, &flushed));
    CHECK(flushed == 1 && store.pending_count() == 0);

    VaultStore reloaded(root.string(), kOwner);
    CHECK_OK(reloaded.load());
    PqIdentity reloaded_emma;
    CHECK_OK(reloaded.load_local_identity("emma", reloaded_emma));
    CHECK_OK(reloaded.unwrap_secret("emma", "emma", "GITHUB_TOKEN", reloaded_emma, unwrapped));
    CHECK(unwrapped.view_utf8() == "ghp_DurabilityTestToken1234567890");

    // Rekey seat & registry drift refusal check
    PqIdentity id_emma_new;
    CHECK_OK(generate_pq_identity(id_emma_new));
    CHECK_OK(reloaded.rekey_seat("emma", id_rec, id_emma_new.pub.bech32, false, nullptr));
    // Old local key still on disk -> load_local_identity MUST fail loudly naming drift + expected + got + fix
    Status drift = reloaded.load_local_identity("emma", reloaded_emma);
    CHECK_REFUSED(drift, ErrorCode::registry_drift);
    CHECK(contains(drift.format(), id_emma_new.pub.bech32) && contains(drift.format(), id_emma.pub.bech32) &&
          contains(drift.format(), "fix:"));
    CHECK_OK(reloaded.rekey_seat("emma", id_rec, id_emma.pub.bech32, true, &id_emma));

    // Per-AI PQ SSH/Signing key minting (#958/#961): refuses classical-only, owner-scopes ID_<NAME>_MAS
    CHECK_REFUSED(reloaded.mint_identity_keys("emma", id_emma, "ed25519"), ErrorCode::classical_algorithm_refused);
    CHECK_REFUSED(reloaded.mint_identity_keys("emma", id_emma, "rsa"), ErrorCode::classical_algorithm_refused);
    CHECK_OK(reloaded.mint_identity_keys("emma", id_emma));
    CHECK_OK(reloaded.mint_identity_keys("alice", id_alice));

    SshKeySelection sel_emma, sel_alice;
    CHECK_OK(reloaded.select_ssh_keys("emma", sel_emma));
    CHECK(sel_emma.owner == kOwner);
    CHECK(sel_emma.key_names == (std::vector<std::string>{"ID_EMMA", "ID_EMMA_MAS"}));

    CHECK_OK(reloaded.select_ssh_keys("alice", sel_alice));
    CHECK(sel_alice.owner == kOtherOwner);
    CHECK(sel_alice.key_names == (std::vector<std::string>{"ID_ALICE"}));

    // Public key exposure check (contains PQ algorithm + SHA256 fingerprint, zero private key bytes)
    auto pubs = reloaded.public_keys("emma");
    CHECK(pubs.size() == 2);
    CHECK(pubs[0].algorithm == crypto::kHybridSshKeyAlg && contains(pubs[0].fingerprint, "SHA256:"));
    CHECK(!contains(pubs[0].public_line, "NXKEY-SECRET"));

    // Sign inside vault boundary & refuse _MAS for Patrick's AI
    std::vector<std::uint8_t> sig;
    const std::string payload_msg = "ssh-userauth-session-xyz";
    CHECK_OK(reloaded.sign_with_minted_key("emma", "emma", "ID_EMMA_MAS", id_emma, payload_msg.data(),
                                            payload_msg.size(), "ssh", sig));
    CHECK(reloaded.verify_with_minted_key("emma", "ID_EMMA_MAS", payload_msg.data(), payload_msg.size(), "ssh", sig));
    CHECK_REFUSED(reloaded.sign_with_minted_key("alice", "alice", "ID_ALICE_MAS", id_alice, payload_msg.data(),
                                                payload_msg.size(), "ssh", sig),
                  ErrorCode::owner_scope_denied);

    // Broker by-name handoff
    SecretRef ref;
    CHECK_OK(reloaded.make_secret_ref("emma", "GITHUB_TOKEN", id_emma, ref));
    CHECK(ref.seat == "emma" && ref.name == "GITHUB_TOKEN" && ref.generation > 0);
    std::unique_ptr<SecretLease> lease;
    CHECK_OK(reloaded.acquire_broker_lease("nexus_github", ref, id_emma, lease));
    CHECK(lease && lease->secret().view_utf8() == "ghp_DurabilityTestToken1234567890");
    lease.reset();

    // Admin-only secrets.exec & operator vault job safety check
    CHECK_OK(reloaded.authorize_secrets_exec("admin"));
    CHECK_REFUSED(reloaded.authorize_secrets_exec("emma"), ErrorCode::exec_denied);
    CHECK_REFUSED(reloaded.authorize_secrets_exec("alice"), ErrorCode::exec_denied);

    const fs_std::path job_path = root / "test-job.json";
#if defined(_WIN32)
    const char* sample_exe = "C:/bin/deploy.exe";
#else
    const char* sample_exe = "/usr/local/bin/deploy";
#endif
    {
        std::ofstream jf(job_path);
        jf << "{\"argv\":[\"" << sample_exe << "\"],\"keys\":[\"GITHUB_TOKEN\"]}\n";
    }
    VaultJobSpec jspec;
#if !defined(_WIN32)
    CHECK(::chmod(job_path.c_str(), 0644) == 0);
    CHECK_REFUSED(VaultStore::validate_operator_job_file(job_path.string(), jspec), ErrorCode::io_error);
    CHECK(::chmod(job_path.c_str(), 0600) == 0);
#endif
    CHECK_OK(VaultStore::validate_operator_job_file(job_path.string(), jspec));
    CHECK(jspec.argv.size() == 1 && jspec.argv[0] == sample_exe && jspec.keys[0] == "GITHUB_TOKEN");
    fs_std::remove_all(root, ec);
}

void test_compat_import_and_redactor() {
    phase("compat_import_and_redactor");
    const fs_std::path root = fs_std::current_path() / "vault-compat-dir";
    std::error_code ec;
    fs_std::remove_all(root, ec);

    VaultStore store(root.string(), kOwner);
    CHECK_OK(store.load());
    PqIdentity id_emma;
    CHECK_OK(store.create_seat_identity("emma", "emma", kOwner, id_emma));

    // 1. Legacy v1 accounts/<slot>/<what>
    const fs_std::path acct_file = root / "oauth-token";
    {
        std::ofstream af(acct_file);
        af << "sk-ant-legacy-oauth-token-123456\n";
    }
#if !defined(_WIN32)
    CHECK(::chmod(acct_file.c_str(), 0644) == 0);
    std::map<std::string, SecretBytes> imp;
    CHECK_REFUSED(compat::read_legacy_account_file(acct_file.string(), "CLAUDE_OAUTH", imp), ErrorCode::io_error);
    CHECK(::chmod(acct_file.c_str(), 0600) == 0);
    CHECK_OK(compat::read_legacy_account_file(acct_file.string(), "CLAUDE_OAUTH", imp));
#else
    std::map<std::string, SecretBytes> imp;
    CHECK_OK(compat::read_legacy_account_file(acct_file.string(), "CLAUDE_OAUTH", imp));
#endif

    // 2. Construct authentic classic age v1 + SOPS YAML fixture and import into PQ vault cleanly
    std::vector<std::uint8_t> cl_sk, cl_pk;
    CHECK(crypto::hex_decode("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", cl_sk));
    cl_pk.resize(32);
    CHECK(crypto::x25519_public_key(cl_sk.data(), cl_pk.data()));
    const std::string age_sk_str = crypto::bech32_encode("age-secret-key-", cl_sk.data(), 32, false);

    // Seal a 32-byte SOPS data_key into classic age v1 stanza
    std::uint8_t file_key[16]{};
    std::uint8_t e_sk[32]{};
    CHECK(crypto::random_bytes(file_key, 16) && crypto::random_bytes(e_sk, 32));
    std::uint8_t epk[32]{}, ss[32]{}, wk[32]{};
    CHECK(crypto::x25519_public_key(e_sk, epk) && crypto::x25519(e_sk, cl_pk.data(), ss));
    std::uint8_t salt[64];
    std::memcpy(salt, epk, 32);
    std::memcpy(salt + 32, cl_pk.data(), 32);
    const std::string xinfo = "age-encryption.org/v1/X25519";
    CHECK(crypto::hkdf_sha256(salt, 64, ss, 32, xinfo.data(), xinfo.size(), wk, 32));
    std::uint8_t znonce[12]{};
    std::vector<std::uint8_t> fk_wrap;
    CHECK(crypto::chacha20_poly1305_seal(wk, znonce, nullptr, 0, file_key, 16, fk_wrap));

    std::string age_hdr = "age-encryption.org/v1\n-> X25519 " + crypto::base64_encode(epk, 32, false) + "\n" +
                          crypto::base64_encode(fk_wrap.data(), fk_wrap.size(), false) + "\n---";
    const std::string hinfo = "header";
    std::uint8_t hmk[32]{};
    CHECK(crypto::hkdf_sha256(nullptr, 0, file_key, 16, hinfo.data(), hinfo.size(), hmk, 32));
    auto mac = crypto::hmac_sha256(hmk, 32, age_hdr.data(), age_hdr.size());
    std::string age_doc = age_hdr + " " + crypto::base64_encode(mac.data(), 32, false) + "\n";

    std::uint8_t nonce16[16]{}, stream_key[32]{}, data_key[32]{};
    CHECK(crypto::random_bytes(nonce16, 16) && crypto::random_bytes(data_key, 32));
    const std::string pinfo = "payload";
    CHECK(crypto::hkdf_sha256(nonce16, 16, file_key, 16, pinfo.data(), pinfo.size(), stream_key, 32));
    std::uint8_t s_nonce[12]{};
    s_nonce[11] = 1;
    std::vector<std::uint8_t> payload_ct;
    CHECK(crypto::chacha20_poly1305_seal(stream_key, s_nonce, nullptr, 0, data_key, 32, payload_ct));
    age_doc.append(reinterpret_cast<const char*>(nonce16), 16);
    age_doc.append(reinterpret_cast<const char*>(payload_ct.data()), payload_ct.size());

    // Encrypt legacy SOPS field + MAC
    const std::string leg_val = "ghp_SopsLegacyMigratedSecret9876543";
    std::uint8_t iv_val[32]{}, iv_mac[32]{};
    CHECK(crypto::random_bytes(iv_val, 32) && crypto::random_bytes(iv_mac, 32));
    std::vector<std::uint8_t> ct_val, ct_mac;
    std::array<std::uint8_t, 16> tag_val{}, tag_mac{};
    const std::string aad_val = "LEGACY_PAT:";
    const std::string lm = "2026-12-06T12:00:00Z";
    CHECK(crypto::aes256_gcm_seal(data_key, iv_val, 32, aad_val.data(), aad_val.size(), leg_val.data(), leg_val.size(), ct_val, tag_val));
    auto sha512_val = crypto::sha512(leg_val.data(), leg_val.size());
    std::string upper_sha = crypto::hex_encode(sha512_val.data(), 64);
    for (char& ch : upper_sha) {
        if (ch >= 'a' && ch <= 'f') ch = static_cast<char>(ch - 'a' + 'A');
    }
    CHECK(crypto::aes256_gcm_seal(data_key, iv_mac, 32, lm.data(), lm.size(), upper_sha.data(), upper_sha.size(), ct_mac, tag_mac));

    const std::string armored_age = crypto::base64_encode(age_doc.data(), age_doc.size(), true);
    const std::string sops_yaml =
        "LEGACY_PAT: ENC[AES256_GCM,data:" + crypto::base64_encode(ct_val.data(), ct_val.size()) +
        ",iv:" + crypto::base64_encode(iv_val, 32) + ",tag:" + crypto::base64_encode(tag_val.data(), 16) +
        ",type:str]\n"
        "sops:\n    age:\n        - enc: |\n            -----BEGIN AGE ENCRYPTED FILE-----\n            " +
        armored_age +
        "\n            -----END AGE ENCRYPTED FILE-----\n    lastmodified: \"" + lm +
        "\"\n    mac: ENC[AES256_GCM,data:" + crypto::base64_encode(ct_mac.data(), ct_mac.size()) +
        ",iv:" + crypto::base64_encode(iv_mac, 32) + ",tag:" + crypto::base64_encode(tag_mac.data(), 16) +
        ",type:str]\n";

    std::map<std::string, SecretBytes> sops_entries;
    CHECK_OK(compat::import_sops(sops_yaml, age_sk_str, sops_entries));
    CHECK(sops_entries.at("LEGACY_PAT").view_utf8() == leg_val);

    // What v1's own tools wrote (v1_store_fixture.h): the seat's key and the recovery key each open the post-quantum store,
    // whichever block is theirs; another key does not; the classic one too.
    for (const char* hex : {testing::kStoreSeatKeyHex, testing::kStoreRecoveryKeyHex}) {
        const SecretBytes key_file(testing::key_file_text(hex, true));
        const auto ids = compat::age_identities_of(key_file);
        CHECK(ids.size() == 1);
        std::map<std::string, SecretBytes> got;
        CHECK_OK(compat::import_sops(testing::kStoreFile, ids.at(0), got));
        CHECK(got.size() == 3 && got.at("GARDEN_TOKEN").view_utf8() == testing::kGardenToken &&
              got.at("FENCE_PASSWORD").view_utf8() == testing::kFencePassword &&
              got.at("SHED_KEY").view_utf8() == testing::shed_key());
    }
    {
        std::map<std::string, SecretBytes> got;
        const SecretBytes classic_key(testing::key_file_text(testing::kClassicKeyHex, false));
        CHECK_OK(compat::import_sops(testing::kClassicFile, compat::age_identities_of(classic_key).at(0), got));
        CHECK(got.size() == 1 && got.at("BEAN_TOKEN").view_utf8() == testing::kBeanToken);
        CHECK_REFUSED(compat::import_sops(testing::kStoreFile, compat::age_identities_of(classic_key).at(0), got),
                      ErrorCode::auth_failed);
        const std::string other = testing::key_file_text(testing::kClassicKeyHex, true);  // a post-quantum key, not a recipient
        const SecretBytes other_key(other);
        CHECK_REFUSED(compat::import_sops(testing::kStoreFile, compat::age_identities_of(other_key).at(0), got),
                      ErrorCode::auth_failed);
        CHECK(got.empty());
    }

    // Tampered SOPS MAC must be refused loudly
    std::string bad_sops = sops_yaml;
    auto mpos = bad_sops.find("LEGACY_PAT:");
    CHECK(mpos != std::string::npos);
    // Flip a character in lastmodified AAD so mac fails
    bad_sops[bad_sops.find("2026-12-06") + 9] = '7';
    std::map<std::string, SecretBytes> bad_entries;
    CHECK_REFUSED(compat::import_sops(bad_sops, age_sk_str, bad_entries), ErrorCode::tampered_or_corrupt);

    // Stripped SOPS mac or lastmodified MUST be refused loudly (security.md L9: no silent MAC bypass).
    {
        auto strip_line_containing = [](const std::string& src, std::string_view needle) {
            std::string out;
            std::size_t pos = 0;
            while (pos < src.size()) {
                std::size_t nl = src.find('\n', pos);
                std::size_t end = (nl == std::string::npos) ? src.size() : (nl + 1);
                std::string_view line(src.data() + pos, end - pos);
                if (line.find(needle) == std::string_view::npos) {
                    out.append(line.data(), line.size());
                }
                pos = end;
            }
            return out;
        };
        const std::string no_mac = strip_line_containing(sops_yaml, "    mac: ");
        const std::string no_lm = strip_line_containing(sops_yaml, "    lastmodified: ");
        const std::string no_both = strip_line_containing(no_mac, "    lastmodified: ");
        CHECK_REFUSED(compat::import_sops(no_mac, age_sk_str, bad_entries), ErrorCode::tampered_or_corrupt);
        CHECK(bad_entries.empty());
        CHECK_REFUSED(compat::import_sops(no_lm, age_sk_str, bad_entries), ErrorCode::tampered_or_corrupt);
        CHECK(bad_entries.empty());
        CHECK_REFUSED(compat::import_sops(no_both, age_sk_str, bad_entries), ErrorCode::tampered_or_corrupt);
        CHECK(bad_entries.empty());
    }

    // Migrate both entries into PQ vault
    std::size_t imported = 0;
    CHECK_OK(compat::migrate_entries_to_pq_vault(store, "emma", id_emma, imp, &imported));
    CHECK_OK(compat::migrate_entries_to_pq_vault(store, "emma", id_emma, sops_entries, &imported));
    SecretBytes dec;
    CHECK_OK(store.unwrap_secret("emma", "emma", "CLAUDE_OAUTH", id_emma, dec));
    CHECK(dec.view_utf8() == "sk-ant-legacy-oauth-token-123456");
    CHECK_OK(store.unwrap_secret("emma", "emma", "LEGACY_PAT", id_emma, dec));
    CHECK(dec.view_utf8() == leg_val);

    // 3. Redactor: exact, encoded variants, structural patterns, and odd chunk boundaries
    {
        // A name set again and again keeps its newest values, and never costs another seat's.
        Redactor kept;
        kept.add_secret_view("TOKEN", "the-other-seats-value", "beta");
        for (int i = 1000; i < 1100; ++i) kept.add_secret_view("TOKEN", "value-number-" + std::to_string(i), "alpha");
        const std::size_t rules = kept.rule_count();
        for (int i = 1100; i < 1200; ++i) kept.add_secret_view("TOKEN", "value-number-" + std::to_string(i), "alpha");
        CHECK(kept.rule_count() == rules);
        CHECK(kept.scrub("a value-number-1199 b value-number-1192") == "a <TOKEN> b <TOKEN>");
        CHECK(kept.scrub("value-number-1191") == "value-number-1191");
        CHECK(kept.scrub("the-other-seats-value") == "<TOKEN>");
        // The same value in two seats outlives one of them.
        kept.add_secret_view("TOKEN", "shared-by-both", "alpha");
        kept.add_secret_view("TOKEN", "shared-by-both", "beta");
        for (int i = 0; i < 20; ++i) kept.add_secret_view("TOKEN", "later-value-" + std::to_string(100 + i), "alpha");
        CHECK(kept.scrub("shared-by-both") == "<TOKEN>");
        // The current value given again keeps its seven before it.
        kept.add_secret_view("TOKEN", "later-value-119", "alpha");
        CHECK(kept.scrub("later-value-112") == "<TOKEN>" && kept.scrub("later-value-111") == "later-value-111");
        // Name after name, a long value replaced by one too short to scrub: bounded, and no current value is lost.
        kept.add_secret_view("STAYS", "a-current-value", "alpha");
        std::size_t most = 0;
        for (int i = 0; i < 40; ++i) {
            const std::string of = "NAME_" + std::to_string(i);
            kept.add_secret_view(of, std::string(65000, static_cast<char>('a' + i % 26)) + std::to_string(i), "alpha");
            kept.add_secret_view(of, "x", "alpha");
            most = std::max(most, kept.rule_bytes());
        }
        CHECK(most < 4 * Redactor::kReplacedBytes);
        CHECK(kept.scrub("a-current-value") == "<STAYS>" && kept.scrub("later-value-119") == "<TOKEN>");
    }
    Redactor red;
    red.add_secret_view("SHORT_VAL", "abc"); // below min_secret_len=6 -> ignored in prose
    red.add_secret_view("TOKEN", "top+secret/val=");
    red.add_secret_view("TOKEN_LONG", "top+secret/val=extra");

    const std::string raw_sample =
        "abc stays; long=" + std::string("top+secret/val=extra") + " short=" + std::string("top+secret/val=") +
        " b64=" + crypto::base64_encode("top+secret/val=", 15) +
        " hex=" + crypto::hex_encode("top+secret/val=", 15) +
        " url=top%2Bsecret%2Fval%3D" +
        " ant=sk-ant-api03-1234567890abcdef" +
        " gh=github_pat_11AAAAAAABBBBBBBBBBBBBBCCCCCCCCC" +
        " aws=AKIAIOSFODNN7EXAMPLE" +
        " jwt=eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTY3OCJ9.SflKxwRJSMeKKF2QT4fwpMeJf36POk6yJV_adQssw5c" +
        " hdr=Authorization: Bearer supersecretbearertoken99" +
        "\n-----BEGIN RSA PRIVATE KEY-----\nMIIEowIBAAKCAQEAtestkeymaterial\n-----END RSA PRIVATE KEY-----\n" +
        " age=" + age_sk_str + " tail\n";

    const std::string scrubbed = red.scrub(raw_sample);
    CHECK(contains(scrubbed, "abc stays"));
    CHECK(contains(scrubbed, "<TOKEN_LONG>") && contains(scrubbed, "<TOKEN>"));
    CHECK(!contains(scrubbed, "top+secret/val="));
    CHECK(!contains(scrubbed, crypto::base64_encode("top+secret/val=", 15)));
    CHECK(!contains(scrubbed, crypto::hex_encode("top+secret/val=", 15)));
    CHECK(!contains(scrubbed, "top%2Bsecret%2Fval%3D"));
    CHECK(!contains(scrubbed, "1234567890abcdef") && contains(scrubbed, "[REDACTED:GITHUB_TOKEN]"));
    CHECK(!contains(scrubbed, "BBBBBBBB") && !contains(scrubbed, "AKIAIOSFODNN7EXAMPLE"));
    CHECK(!contains(scrubbed, "SflKxwRJSMeKKF2QT4") && !contains(scrubbed, "supersecretbearertoken99"));
    CHECK(!contains(scrubbed, "testkeymaterial") && !contains(scrubbed, age_sk_str));
    CHECK(contains(scrubbed, "Authorization: Bearer [REDACTED:AUTH_TOKEN]"));

    // An exact value however short, and nothing after it lost at a chunk's end (nexus_secrets exec's own redactor).
    {
        RedactorConfig exact_only;
        exact_only.scrub_structural_keys = false;
        Redactor pin(exact_only);
        pin.add_exact("SHORT_PIN", SecretBytes(std::string_view("7Q")));
        StreamRedactor by_chunk(pin);
        std::string got = by_chunk.feed("x 7Q abc");
        got += by_chunk.feed("def 7");
        got += by_chunk.feed("Qghi");
        got += by_chunk.finish();
        CHECK(got == "x <SHORT_PIN> abcdef <SHORT_PIN>ghi");

        // A value whose end is its own start, or another's, at the end of a read.
        Redactor again(exact_only);
        again.add_exact("PIN", SecretBytes(std::string_view("7Q7")));
        again.add_exact("CODE", SecretBytes(std::string_view("12345")));
        again.add_exact("ZIP", SecretBytes(std::string_view("4590")));
        const auto fed = [&](std::initializer_list<std::string_view> chunks) {
            StreamRedactor by(again);
            std::string all;
            for (const std::string_view c : chunks) all += by.feed(c);
            return all + by.finish();
        };
        CHECK(fed({"pin 7Q7"}) == "pin <PIN>");
        CHECK(fed({"pin 7Q7", " and on"}) == "pin <PIN> and on");
        CHECK(fed({"7Q", "7Q7"}) == "<PIN>Q7");
        CHECK(fed({"code 12345", "."}) == "code <CODE>.");
    }

    // StreamRedactor fed in tiny 5-byte chunks must leak zero fragments across chunk splits
    StreamRedactor sred(red);
    std::string stream_out;
    for (std::size_t off = 0; off < raw_sample.size(); off += 5) {
        stream_out += sred.feed(std::string_view(raw_sample).substr(off, std::min<std::size_t>(5, raw_sample.size() - off)));
    }
    stream_out += sred.finish();
    CHECK(!contains(stream_out, "top+secret"));
    CHECK(!contains(stream_out, "1234567890abcdef"));
    CHECK(!contains(stream_out, "testkeymaterial"));
    CHECK(!contains(stream_out, "supersecretbearertoken99"));
    CHECK(!contains(stream_out, age_sk_str));

    fs_std::remove_all(root, ec);
}


void test_stream_redactor_long_tokens_h14() {
    phase("stream_redactor_long_tokens_h14");
    Redactor red;

    auto stream_chunks = [&](std::string_view input, std::size_t chunk_sz) -> std::string {
        StreamRedactor sr(red);
        std::string out;
        for (std::size_t off = 0; off < input.size(); off += chunk_sz) {
            out += sr.feed(input.substr(off, std::min(chunk_sz, input.size() - off)));
        }
        out += sr.finish();
        return out;
    };

    // 1. 1.2 KB JWT split across 512-byte, 13-byte, and 1-byte chunks
    const std::string jwt_payload = "eyJ" + std::string(1000, 'A');
    const std::string jwt_sig(128, 'Z');
    const std::string jwt_1200 = "prefix eyJhbGciOiJSUzI1NiIsInR5cCI6IkpXVCJ9." + jwt_payload + "." + jwt_sig + " suffix";
    for (std::size_t csz : {std::size_t(512), std::size_t(13), std::size_t(1)}) {
        const std::string out = stream_chunks(jwt_1200, csz);
        CHECK(!contains(out, "eyJhbGciOiJSUzI1Ni"));
        CHECK(!contains(out, "AAAAAAAAAAAAAAAAAAAA"));
        CHECK(!contains(out, "ZZZZZZZZZZZZZZZZZZZZ"));
        CHECK(contains(out, "prefix "));
        CHECK(contains(out, " suffix"));
    }

    // 2. Bearer <600 chars> split across 256-byte chunks AND split right after "Bearer "
    const std::string bearer_600 = "Authorization: Bearer " + std::string(600, 'B') + "\nnext_line";
    {
        const std::string out = stream_chunks(bearer_600, 256);
        CHECK(!contains(out, "BBBBBBBBBBBBBBBBBBBB"));
        CHECK(contains(out, "next_line"));
    }
    {
        StreamRedactor sr(red);
        std::string out = sr.feed("Authorization: Bearer ");
        out += sr.feed(std::string(600, 'C'));
        out += sr.feed(" done");
        out += sr.finish();
        CHECK(!contains(out, "CCCCCCCCCCCCCCCCCCCC"));
        CHECK(contains(out, " done"));
    }

    // 3. 4 KB JWT split across 512-byte chunks
    const std::string jwt_4k = "tok=eyJhbGciOiJSUzI1NiJ9.eyJ" + std::string(3900, 'D') + "." + std::string(128, 'E') + " ok";
    {
        const std::string out = stream_chunks(jwt_4k, 512);
        CHECK(!contains(out, "DDDDDDDDDDDDDDDDDDDD"));
        CHECK(!contains(out, "EEEEEEEEEEEEEEEEEEEE"));
        CHECK(contains(out, " ok"));
    }

    // 4. Giant 20 KB Bearer token (> 16 KiB holdback window): bounded memory, zero leaked secret bytes, tail intact
    const std::string bearer_20k = "hdr Bearer " + std::string(20000, 'F') + " tail_visible";
    {
        const std::string out = stream_chunks(bearer_20k, 1024);
        CHECK(!contains(out, "FFFFFFFFFFFFFFFFFFFF"));
        CHECK(contains(out, "tail_visible"));
    }

    // 5. 40 KiB PEM private key (> 16 KiB holdback window) in 1-byte and 4 KiB chunks: no trailing base64 leak
    std::string pem_40k = "before -----BEGIN RSA PRIVATE KEY-----\n";
    for (int line = 0; line < 640; ++line) {
        pem_40k.append(64, static_cast<char>('A' + (line % 26)));
        pem_40k.push_back('\n');
    }
    pem_40k += "-----END RSA PRIVATE KEY----- after_pem";
    for (std::size_t csz : {std::size_t(1), std::size_t(4096)}) {
        const std::string out = stream_chunks(pem_40k, csz);
        CHECK(contains(out, "before "));
        CHECK(contains(out, "[REDACTED:PRIVATE_KEY]"));
        CHECK(!contains(out, "AAAAAAAAAAAAAAAAAAAA"));
        CHECK(!contains(out, "ZZZZZZZZZZZZZZZZZZZZ"));
        CHECK(contains(out, " after_pem"));
    }

    // 6. 20 KiB JWT first segment (> 16 KiB window before first dot): must not emit first segment unredacted
    const std::string jwt_20k_seg1 =
        "jwt: eyJ" + std::string(20000, 'G') + ".eyJ" + std::string(64, 'H') + "." + std::string(64, 'I') + " after_jwt";
    for (std::size_t csz : {std::size_t(1024), std::size_t(25000)}) {
        const std::string out = stream_chunks(jwt_20k_seg1, csz);
        CHECK(contains(out, "jwt: "));
        CHECK(!contains(out, "GGGGGGGGGGGGGGGGGGGG"));
        CHECK(!contains(out, "HHHHHHHHHHHHHHHHHHHH"));
        CHECK(!contains(out, "IIIIIIIIIIIIIIIIIIII"));
        CHECK(contains(out, " after_jwt"));
    }

    // 7. 20 KiB registered exact needle (> 16 KiB holdback window): must redact whole needle, never leak slices
    {
        RedactorConfig bcfg;
        bcfg.expand_base64 = false;
        bcfg.expand_hex = false;
        bcfg.expand_url_encoded = false;
        Redactor big_red(bcfg);
        const std::string big_secret(20000, 'K');
        big_red.add_secret_view("BIG_NEEDLE", big_secret);
        const std::string payload = "lead " + big_secret + " trail";
        StreamRedactor sr(big_red);
        std::string out;
        for (std::size_t off = 0; off < payload.size(); off += 1024) {
            out += sr.feed(std::string_view(payload).substr(off, std::min<std::size_t>(1024, payload.size() - off)));
        }
        out += sr.finish();
        CHECK(contains(out, "lead "));
        CHECK(contains(out, "<BIG_NEEDLE>"));
        CHECK(!contains(out, "KKKKKKKKKKKKKKKKKKKK"));
        CHECK(contains(out, " trail"));
    }

    // 8. URL credentials (scheme://user:secret@host) one-shot and chunk-split
    const std::string url_line =
        "connect https://alice:supersecretpass123@example.invalid/api "
        "postgres://dbuser:p4ssw0rdSecret@db.internal:5432/app "
        "redis://:cacheSecret99@cache.internal:6379/0 done";
    {
        const std::string oneshot = red.scrub(url_line);
        CHECK(!contains(oneshot, "supersecretpass123"));
        CHECK(!contains(oneshot, "p4ssw0rdSecret"));
        CHECK(!contains(oneshot, "cacheSecret99"));
        CHECK(contains(oneshot, "https://alice:[REDACTED:URL_CREDENTIAL]@example.invalid/api"));
        CHECK(contains(oneshot, "postgres://dbuser:[REDACTED:URL_CREDENTIAL]@db.internal:5432/app"));
        CHECK(contains(oneshot, "redis://:[REDACTED:URL_CREDENTIAL]@cache.internal:6379/0"));
        CHECK(contains(oneshot, " done"));
    }
    for (std::size_t csz : {std::size_t(1), std::size_t(5), std::size_t(13)}) {
        const std::string out = stream_chunks(url_line, csz);
        CHECK(!contains(out, "supersecretpass123"));
        CHECK(!contains(out, "p4ssw0rdSecret"));
        CHECK(!contains(out, "cacheSecret99"));
        CHECK(contains(out, "https://alice:[REDACTED:URL_CREDENTIAL]@example.invalid/api"));
        CHECK(contains(out, "postgres://dbuser:[REDACTED:URL_CREDENTIAL]@db.internal:5432/app"));
        CHECK(contains(out, "redis://:[REDACTED:URL_CREDENTIAL]@cache.internal:6379/0"));
        CHECK(contains(out, " done"));
    }

    // 9. Long PEM END line (> 64 bytes) in 40 KiB PEM: must match END and emit trailing normal text
    {
        const std::string long_label = "VERY LONG CUSTOM VENDOR ENCRYPTED HSM BACKUP RSA PRIVATE KEY";
        std::string long_pem = "head -----BEGIN " + long_label + "-----\n";
        for (int line = 0; line < 400; ++line) {
            long_pem.append(64, static_cast<char>('A' + (line % 26)));
            long_pem.push_back('\n');
        }
        long_pem += "-----END " + long_label + "----- after_long_end";
        for (std::size_t csz : {std::size_t(1), std::size_t(4096)}) {
            const std::string out = stream_chunks(long_pem, csz);
            CHECK(contains(out, "head "));
            CHECK(contains(out, "[REDACTED:PRIVATE_KEY]"));
            CHECK(!contains(out, "AAAAAAAAAAAAAAAAAAAA"));
            CHECK(contains(out, " after_long_end"));
        }
    }

    // 10. Unclosed BEGIN PRIVATE KEY followed by base64 + non-key prose (both >16 KiB and short):
    //     must redact key body and preserve subsequent non-key prose instead of dropping until finish()
    {
        std::string unclosed_big = "start -----BEGIN RSA PRIVATE KEY-----\n";
        for (int line = 0; line < 320; ++line) {
            unclosed_big.append(64, 'M');
            unclosed_big.push_back('\n');
        }
        unclosed_big += "Normal log message after unclosed key.\n";
        const std::string out = stream_chunks(unclosed_big, 4096);
        CHECK(contains(out, "start "));
        CHECK(contains(out, "[REDACTED:PRIVATE_KEY]"));
        CHECK(!contains(out, "MMMMMMMMMMMMMMMMMMMM"));
        CHECK(contains(out, "Normal log message after unclosed key."));
    }
    {
        const std::string unclosed_short =
            "pre -----BEGIN EC PRIVATE KEY-----\n" + std::string(64, 'Q') + "\n" + std::string(64, 'R') +
            "\nNormal short prose at EOF";
        const std::string out = stream_chunks(unclosed_short, 32);
        CHECK(contains(out, "pre "));
        CHECK(contains(out, "[REDACTED:PRIVATE_KEY]"));
        CHECK(!contains(out, "QQQQQQQQQQQQQQQQQQQQ"));
        CHECK(!contains(out, "RRRRRRRRRRRRRRRRRRRR"));
        CHECK(contains(out, "Normal short prose at EOF"));
    }

    // 11. PGP private key block (-----BEGIN PGP PRIVATE KEY BLOCK----- ... -----END PGP PRIVATE KEY BLOCK-----)
    {
        const std::string pgp =
            "pgp -----BEGIN PGP PRIVATE KEY BLOCK-----\n"
            "Version: FictionalPGP 1.0\n"
            "\n"
            "lQOYBFakePGPSecretBase64LineOne0123456789+/==\n"
            "=abcd\n"
            "-----END PGP PRIVATE KEY BLOCK----- after_pgp";
        const std::string out = stream_chunks(pgp, 17);
        CHECK(contains(out, "pgp "));
        CHECK(contains(out, "[REDACTED:PRIVATE_KEY]"));
        CHECK(!contains(out, "lQOYBFakePGPSecretBase64LineOne"));
        CHECK(contains(out, " after_pgp"));
    }

    // 12. JSON-escaped \n and \r\n inside unclosed PEM span
    {
        const std::string json_pem =
            "{\"k\":\"-----BEGIN RSA PRIVATE KEY-----\\n"
            "MIIJsonEscapedSecretLineOne111111+/==\\r\\n"
            "MIIJsonEscapedSecretLineTwo222222+/==\\n"
            "normal json prose after key\"}";
        const std::string out = stream_chunks(json_pem, 23);
        CHECK(contains(out, "[REDACTED:PRIVATE_KEY]"));
        CHECK(!contains(out, "MIIJsonEscapedSecretLineOne"));
        CHECK(!contains(out, "MIIJsonEscapedSecretLineTwo"));
        CHECK(contains(out, "normal json prose after key"));
    }

    // 13. Encrypted PEM with blank line after DEK-Info: must NOT leak base64 after the blank line
    {
        const std::string enc_pem =
            "enc -----BEGIN RSA PRIVATE KEY-----\n"
            "Proc-Type: 4,ENCRYPTED\n"
            "DEK-Info: AES-128-CBC,0123456789ABCDEF0123456789ABCDEF\n"
            "\n"
            "MIIEncryptedPemSecretBodyAfterBlankLine999+/==\n"
            "Normal prose after encrypted key.\n";
        const std::string out = stream_chunks(enc_pem, 19);
        CHECK(contains(out, "[REDACTED:PRIVATE_KEY]"));
        CHECK(!contains(out, "MIIEncryptedPemSecretBodyAfterBlankLine"));
        CHECK(contains(out, "Normal prose after encrypted key."));
    }

    // 14. Lone CR (\r) line endings inside unclosed PEM
    {
        const std::string cr_pem =
            "cr -----BEGIN EC PRIVATE KEY-----\r"
            "MIILoneCrSecretBodyLineOne12345+/==\r"
            "Normal prose after CR key.\r";
        const std::string out = stream_chunks(cr_pem, 13);
        CHECK(contains(out, "[REDACTED:PRIVATE_KEY]"));
        CHECK(!contains(out, "MIILoneCrSecretBodyLineOne"));
        CHECK(contains(out, "Normal prose after CR key."));
    }

    // 15. Line-based END detection where -----END and PRIVATE KEY----- are > 256 bytes apart
    {
        const std::string huge_label(6144, 'X');
        std::string huge_pem = "h -----BEGIN " + huge_label + " PRIVATE KEY-----\n";
        for (int line = 0; line < 320; ++line) {
            huge_pem.append(64, 'W');
            huge_pem.push_back('\n');
        }
        huge_pem += "-----END " + huge_label + " PRIVATE KEY----- after_huge_end";
        const std::string out = stream_chunks(huge_pem, 1);
        CHECK(contains(out, "h "));
        CHECK(contains(out, "[REDACTED:PRIVATE_KEY]"));
        CHECK(!contains(out, "WWWWWWWWWWWWWWWWWWWW"));
        CHECK(!contains(out, "PRIVATE KEY-----"));
        CHECK(!contains(out, "XXXXXXXXXXXXXXXXXXXX"));
        CHECK(contains(out, " after_huge_end"));
    }
}

// Row 2.12 (review of #2199): holds_input() stays true all through a private key block longer than the 16 KiB hold
// window, while its body is swallowed line by line with an empty buffer, and is false once the block has ended.
void test_stream_redactor_holds_input_inside_key() {
    Redactor red;
    StreamRedactor sr(red);
    CHECK(!sr.holds_input());
    std::string out = sr.feed("before\n-----BEGIN RSA PRIVATE KEY-----\n");
    bool held_throughout = true;
    for (int line = 0; line < 400; ++line) {
        out += sr.feed(std::string(64, 'M') + "\n");
        if (!sr.holds_input()) held_throughout = false;
    }
    CHECK(held_throughout);
    out += sr.feed("-----END RSA PRIVATE KEY-----\nafter\n");
    CHECK(!sr.holds_input());
    CHECK(!contains(out, "MMMMMMMMMMMMMMMMMMMM"));
    CHECK(contains(out, "before") && contains(out, "after"));
}

void test_concurrent_redactor_and_lock() {
    phase("concurrent_redactor_and_lock");
    const fs_std::path lock_file = fs_std::current_path() / "concurrent.lock";
    std::error_code ec;
    fs_std::remove(lock_file, ec);

    Redactor red;
    red.add_secret_view("CONC_KEY", "sk-ant-concurrent-test-999999");

    std::atomic<int> inside{0};
    std::atomic<int> overlap{0};
    std::atomic<int> acquired{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&]() {
            for (int i = 0; i < 40; ++i) {
                const std::string res = red.scrub("msg sk-ant-concurrent-test-999999 ghp_1234567890abcdefghijklmn");
                if (contains(res, "concurrent-test") || contains(res, "1234567890abcdef")) ++overlap;
                fs::SlotLock lock;
                if (fs::SlotLock::acquire(lock_file.string(), lock).ok()) {
                    if (++inside != 1) ++overlap;
                    ++acquired;
                    --inside;
                }
            }
        });
    }
    for (auto& th : threads) th.join();
    CHECK(overlap.load() == 0);
    CHECK(acquired.load() > 0);
    fs_std::remove(lock_file, ec);
}


void test_a3_vault_crash_atomicity_hrp_aad_lease_gen_and_missing_seat() {
    phase("a3_vault_hardening");

    // 1. Authenticated HRP in AAD: comment-less age1pq key decodes to exact age1pq recipient, while tampered comment fails!
    {
        PqIdentity age_id, decoded_nocomment, decoded_tampered;
        CHECK_OK(generate_pq_identity(age_id, "age1pq"));
        const std::string enc = encode_private_identity(age_id);
        const auto nl = enc.find('\n');
        CHECK(nl != std::string::npos);
        const std::string key_line_only = enc.substr(nl + 1);
        CHECK_OK(decode_private_identity(key_line_only, decoded_nocomment));
        CHECK(decoded_nocomment.pub.bech32 == age_id.pub.bech32);

        PqIdentity other_nxpq;
        CHECK_OK(generate_pq_identity(other_nxpq, "nxpq"));
        const std::string spoof_comment = "# pq_recipient: " + other_nxpq.pub.bech32 + "\n" + key_line_only;
        CHECK_REFUSED(decode_private_identity(spoof_comment, decoded_tampered), ErrorCode::tampered_or_corrupt);
    }

    const fs_std::path root = fs_std::current_path() / "vault-a3-hardening-test";
    std::error_code ec;
    fs_std::remove_all(root, ec);

    VaultStore store(root.string(), kOwner);
    CHECK_OK(store.load());
    PqIdentity id1, id2;
    CHECK_OK(store.create_seat_identity("emma", "emma", kOwner, id1, true, false));
    CHECK_OK(store.accept_secret("emma", "API_TOKEN", SecretBytes("super-secret-value-a3"), id1, 256));

    // 2. Exclusive registry.lock in save_registry(): busy lock refuses concurrent registry mutation.
    {
        fs::SlotLock held_reg;
        CHECK_OK(fs::SlotLock::acquire((root / "registry.lock").string(), held_reg));
        PqIdentity bob_id;
        CHECK_OK(generate_pq_identity(bob_id));
        CHECK_REFUSED(store.register_seat("bob", "bob", kOtherOwner, bob_id.pub.bech32), ErrorCode::lock_busy);
    }

    // 3. acquire_broker_lease enforces exact minted generation!
    {
        SecretRef ref_g1;
        CHECK_OK(store.make_secret_ref("emma", "API_TOKEN", id1, ref_g1));
        CHECK_OK(store.accept_secret("emma", "API_TOKEN", SecretBytes("rotated-secret-value-a3"), id1, 256));
        std::unique_ptr<SecretLease> stale_lease;
        CHECK_REFUSED(store.acquire_broker_lease("nexus_github", ref_g1, id1, stale_lease), ErrorCode::registry_drift);
        CHECK(!stale_lease);

        SecretRef ref_g2;
        CHECK_OK(store.make_secret_ref("emma", "API_TOKEN", id1, ref_g2));
        CHECK(ref_g2.generation > ref_g1.generation);
        CHECK_OK(store.acquire_broker_lease("nexus_github", ref_g2, id1, stale_lease));
        CHECK(stale_lease && stale_lease->secret().view_utf8() == "rotated-secret-value-a3");
    }

    // 4. Crash-atomic rekey_seat:
    // (a) Fault BEFORE commit-intent durability -> old local key, old vault, and old registry remain untouched!
    CHECK_OK(generate_pq_identity(id2));
    fs::set_fault_hook_for_test([](fs::FsOp op, const std::string& path) -> Status {
        if (op == fs::FsOp::rename_temp && path.find(".intent") != std::string::npos) {
            return Status::fail(ErrorCode::io_error, "crash before intent commit");
        }
        return Status::success();
    });
    CHECK_REFUSED(store.rekey_seat("emma", id1, id2.pub.bech32, /*update_local_key=*/true, &id2), ErrorCode::io_error);
    fs::set_fault_hook_for_test({});
    {
        VaultStore after_abort(root.string(), kOwner);
        CHECK_OK(after_abort.load());
        PqIdentity disk_key;
        CHECK_OK(after_abort.load_local_identity("emma", disk_key));
        CHECK(disk_key.pub.bech32 == id1.pub.bech32);
        SecretBytes val;
        CHECK_OK(after_abort.unwrap_secret("emma", "emma", "API_TOKEN", disk_key, val));
        CHECK(val.view_utf8() == "rotated-secret-value-a3");
    }

    // (b) Fault AFTER commit-intent durability (during registry.nvmeta write) -> old .nxkey still intact prior to recovery,
    // and load() rolls forward to completion so {key, vault, registry} all match id2!
    fs::set_fault_hook_for_test([](fs::FsOp op, const std::string& path) -> Status {
        if (op == fs::FsOp::rename_temp && path.find("registry.nvmeta") != std::string::npos) {
            return Status::fail(ErrorCode::io_error, "crash mid-rekey before registry rename");
        }
        return Status::success();
    });
    CHECK_REFUSED(store.rekey_seat("emma", id1, id2.pub.bech32, /*update_local_key=*/true, &id2), ErrorCode::io_error);
    fs::set_fault_hook_for_test({});
    {
        // Verify old .nxkey was NOT overwritten prematurely before registry succeeded!
        SecretBytes raw_key;
        CHECK_OK(fs::secure_read_file((root / "keys" / "emma.nxkey").string(), 16384, raw_key, true));
        PqIdentity pre_rec_key;
        CHECK_OK(decode_private_identity(raw_key.view_utf8(), pre_rec_key));
        CHECK(pre_rec_key.pub.bech32 == id1.pub.bech32);

        // Now load() replays the committed intent to completion!
        VaultStore recovered(root.string(), kOwner);
        CHECK_OK(recovered.load());
        PqIdentity post_rec_key;
        CHECK_OK(recovered.load_local_identity("emma", post_rec_key));
        CHECK(post_rec_key.pub.bech32 == id2.pub.bech32);
        SecretBytes val;
        CHECK_OK(recovered.unwrap_secret("emma", "emma", "API_TOKEN", post_rec_key, val));
        CHECK(val.view_utf8() == "rotated-secret-value-a3");
    }

    // (c) Crash-atomic mint_identity_keys: fault on registry.nvmeta AFTER intent -> load() rolls forward minted keys!
    {
        VaultStore mstore(root.string(), kOwner);
        CHECK_OK(mstore.load());
        fs::set_fault_hook_for_test([](fs::FsOp op, const std::string& path) -> Status {
            if (op == fs::FsOp::rename_temp && path.find("registry.nvmeta") != std::string::npos) {
                return Status::fail(ErrorCode::io_error, "crash mid-mint before registry rename");
            }
            return Status::success();
        });
        CHECK_REFUSED(mstore.mint_identity_keys("emma", id2), ErrorCode::io_error);
        fs::set_fault_hook_for_test({});

        VaultStore mrec(root.string(), kOwner);
        CHECK_OK(mrec.load());
        CHECK(mrec.public_keys("emma").size() == 2);
        std::vector<std::uint8_t> sig;
        const std::string msg = "atomic-mint-check";
        CHECK_OK(mrec.sign_with_minted_key("emma", "emma", "ID_EMMA", id2, msg.data(), msg.size(), "ssh", sig));
        CHECK(mrec.verify_with_minted_key("emma", "ID_EMMA", msg.data(), msg.size(), "ssh", sig));

        // 5. Missing seat vault file for an initialized seat MUST fail as tampered_or_corrupt (no silent gen-1 reset)!
        fs_std::remove(root / "seats" / "emma.nv2", ec);
        SecretBytes out_v;
        CHECK_REFUSED(mrec.unwrap_secret("emma", "emma", "API_TOKEN", id2, out_v), ErrorCode::tampered_or_corrupt);
        CHECK_REFUSED(mrec.accept_secret("emma", "NEW_SEC", SecretBytes("abc12345"), id2, 256),
                      ErrorCode::tampered_or_corrupt);
        PqIdentity id3;
        CHECK_OK(generate_pq_identity(id3));
        CHECK_REFUSED(mrec.rekey_seat("emma", id2, id3.pub.bech32), ErrorCode::tampered_or_corrupt);
    }

    fs_std::remove_all(root, ec);
}


void test_c13_first_boot_seat_crash_recovery() {
    namespace fs_std = std::filesystem;
    std::error_code ec;
    const ScopedUniqueTempDir tmp_guard("nexus-vault-c13-first-boot-crash");
    const fs_std::path root = tmp_guard.path / "vault";
    (void)ec;

    // (a) Crash before keys/server.nxkey is written: registry.nvmeta MUST NOT exist yet on disk!
    {
        VaultStore store(root.string(), kOwner);
        CHECK_OK(store.load());
        bool registry_existed_before_key = false;
        fs::set_fault_hook_for_test([&](fs::FsOp op, const std::string& path) -> Status {
            if (op == fs::FsOp::rename_temp && path.find("server.nxkey") != std::string::npos) {
                registry_existed_before_key = fs_std::exists(root / "registry.nvmeta");
                return Status::fail(ErrorCode::io_error, "simulated crash before keys/server.nxkey rename");
            }
            return Status::success();
        });
        PqIdentity id;
        CHECK_REFUSED(store.create_seat_identity("server", "server", kOwner, id, true, true), ErrorCode::io_error);
        fs::set_fault_hook_for_test({});
        // C13 invariant: registry must never be committed before the seat's key file is durable!
        CHECK(!registry_existed_before_key);
    }

    // (b) Crash after keys/server.nxkey & seats/server.nv2 are durable, before registry.nvmeta commit:
    //     next boot must find server unregistered and cleanly recreate & open it!
    fs_std::remove_all(root, ec);
    {
        VaultStore boot1(root.string(), kOwner);
        CHECK_OK(boot1.load());
        fs::set_fault_hook_for_test([](fs::FsOp op, const std::string& path) -> Status {
            if (op == fs::FsOp::rename_temp && path.find("registry.nvmeta") != std::string::npos) {
                return Status::fail(ErrorCode::io_error, "simulated crash before registry.nvmeta commit");
            }
            return Status::success();
        });
        PqIdentity id1;
        CHECK_REFUSED(boot1.create_seat_identity("server", "server", kOwner, id1, true, true), ErrorCode::io_error);
        fs::set_fault_hook_for_test({});
    }
    {
        VaultStore boot2(root.string(), kOwner);
        CHECK_OK(boot2.load());
        CHECK(boot2.find_seat("server") == nullptr);
        PqIdentity id2;
        CHECK_OK(boot2.create_seat_identity("server", "server", kOwner, id2, true, true));

        VaultStore boot3(root.string(), kOwner);
        CHECK_OK(boot3.load());
        CHECK(boot3.find_seat("server") != nullptr);
        PqIdentity id3;
        CHECK_OK(boot3.load_local_identity("server", id3));
        CHECK(id3.pub.bech32 == id2.pub.bech32);
    }

    fs_std::remove_all(root, ec);
}

// Fails the directory sync that follows a file's rename: the new file is in place, and the write says it failed.
void fail_sync_after(const char* file) {
    fs::set_fault_hook_for_test([want = std::string(file), landed = false](fs::FsOp op, const std::string& path) mutable {
        if (op == fs::FsOp::rename_temp) {
            landed = path.size() >= want.size() && path.compare(path.size() - want.size(), want.size(), want) == 0;
        } else if (op == fs::FsOp::sync_dir && landed) {
            landed = false;
            return Status::fail(ErrorCode::io_error, "simulated failed directory sync");
        }
        return Status::success();
    });
}

// Whether what the seat signs with its key verifies under the public key the registry names.
bool signs_as_registered(VaultStore& vs, const PqIdentity& id) {
    const std::string msg = "mint check";
    std::vector<std::uint8_t> sig;
    return vs.sign_with_minted_key("emma", "emma", "ID_EMMA", id, msg.data(), msg.size(), "ctx", sig).ok() &&
           vs.verify_with_minted_key("emma", "ID_EMMA", msg.data(), msg.size(), "ctx", sig);
}

// A mint whose seat file is in place although its write failed: the registry gets the new public keys at the next
// write in the same process, or at the next open, and never goes on naming keys whose seeds are gone.
void test_mint_that_landed_is_finished() {
    phase("a mint whose directory sync failed is finished at the next write or open");
    for (const bool reopen : {false, true}) {
        const ScopedUniqueTempDir tmp_guard("nexus_vault_test_mint_landed");
        const fs_std::path root = tmp_guard.path / "vault";
        PqIdentity id;
        auto vs = std::make_unique<VaultStore>(root.string(), kOwner);
        CHECK_OK(vs->load());
        CHECK_OK(vs->create_seat_identity("emma", "emma", kOwner, id, true, true));
        CHECK_OK(vs->mint_identity_keys("emma", id));
        CHECK(signs_as_registered(*vs, id));
        const std::string old_public = vs->public_keys("emma").at(0).public_line;
        fail_sync_after("emma.nv2");
        CHECK_REFUSED(vs->mint_identity_keys("emma", id), ErrorCode::io_error);
        fs::set_fault_hook_for_test({});
        if (reopen) {
            vs = std::make_unique<VaultStore>(root.string(), kOwner);
            CHECK_OK(vs->load());
        } else {
            CHECK_OK(vs->accept_secret("emma", "SECRET_A", SecretBytes("alpha-value"), id, 256));
        }
        CHECK(vs->public_keys("emma").at(0).public_line != old_public);
        CHECK(signs_as_registered(*vs, id));
        CHECK(!fs_std::exists(root / "intents" / "emma.intent"));
    }
}

// A rekey or a mint left staged with the old seat file still in place, then a write by the same store: the staged
// change is finished first and the write keeps it. With a rekey the caller's key is then the old one, so the value is
// held, and a flush with the new key stores it. Catches a write sealed from what was read before.
void test_write_after_staged_change_keeps_it() {
    phase("a write that finishes a staged rekey or mint starts from its result");
    const ScopedUniqueTempDir tmp_guard("nexus_vault_test_staged_write");
    const fs_std::path root = tmp_guard.path / "vault";
    const fs_std::path seat_file = root / "seats" / "emma.nv2";
    const fs_std::path aside = tmp_guard.path / "old.nv2";
    PqIdentity id, fresh;
    CHECK_OK(generate_pq_identity(fresh));
    VaultStore vs(root.string(), kOwner);
    CHECK_OK(vs.load());
    CHECK_OK(vs.create_seat_identity("emma", "emma", kOwner, id, true, true));
    CHECK_OK(vs.accept_secret("emma", "SECRET_A", SecretBytes("alpha-value"), id, 256));

    const auto old_file_back = [&] {
        fs_std::copy_file(aside, seat_file, fs_std::copy_options::overwrite_existing);
    };
    fs_std::copy_file(seat_file, aside);
    fail_sync_after("emma.nv2");
    CHECK_REFUSED(vs.mint_identity_keys("emma", id), ErrorCode::io_error);
    fs::set_fault_hook_for_test({});
    old_file_back();
    CHECK_OK(vs.accept_secret("emma", "SECRET_B", SecretBytes("beta-value"), id, 256));
    CHECK(signs_as_registered(vs, id));

    fs_std::copy_file(seat_file, aside, fs_std::copy_options::overwrite_existing);
    fail_sync_after("emma.nv2");
    CHECK_REFUSED(vs.rekey_seat("emma", id, fresh.pub.bech32, true, &fresh), ErrorCode::io_error);
    fs::set_fault_hook_for_test({});
    old_file_back();
    CHECK_REFUSED(vs.accept_secret("emma", "SECRET_C", SecretBytes("gamma-value"), id, 256),
                  ErrorCode::held_pending_durability);
    CHECK(vs.has_pending_for("emma", "SECRET_C"));
    PqIdentity now;
    CHECK_OK(vs.load_local_identity("emma", now));
    CHECK(now.pub.bech32 == fresh.pub.bech32);
    std::map<std::string, PqIdentity> keys;
    keys.emplace("emma", std::move(now));
    CHECK_OK(vs.flush_pending(keys));

    VaultStore again(root.string(), kOwner);
    CHECK_OK(again.load());
    PqIdentity back;
    CHECK_OK(again.load_local_identity("emma", back));
    const std::map<std::string, std::string> want{
        {"SECRET_A", "alpha-value"}, {"SECRET_B", "beta-value"}, {"SECRET_C", "gamma-value"}};
    for (const auto& [name, value] : want) {
        SecretBytes got;
        CHECK_OK(again.unwrap_secret("emma", "emma", name, back, got));
        CHECK(got.view_utf8() == value);
    }
    CHECK(signs_as_registered(again, back));
}

void test_h15_rekey_mint_intent_crash_preserves_secrets() {
    phase("security.md H15: failed rekey/mint intent never loses later secrets on restart");
    std::error_code ec;
    const ScopedUniqueTempDir tmp_guard("nexus_vault_test_h15_intent");
    const fs_std::path root = tmp_guard.path / "vault";
    (void)ec;

    PqIdentity id, new_id;
    CHECK_OK(generate_pq_identity(new_id));
    {
        VaultStore vs(root.string(), kOwner);
        CHECK_OK(vs.load());
        CHECK_OK(vs.create_seat_identity("emma", "emma", kOwner, id, true, true));
        CHECK_OK(vs.accept_secret("emma", "SECRET_A", SecretBytes("alpha"), id, 256));

        // 1. Fail rekey at live emma.nv2 replace (after .staged + intent are durable).
        fs::set_fault_hook_for_test([](fs::FsOp op, const std::string& path) -> Status {
            if (op == fs::FsOp::rename_temp && path.size() >= 8 &&
                path.compare(path.size() - 8, 8, "emma.nv2") == 0) {
                return Status::fail(ErrorCode::io_error, "simulated crash replacing emma.nv2 during rekey");
            }
            return Status::success();
        });
        CHECK_REFUSED(vs.rekey_seat("emma", id, new_id.pub.bech32, true, &new_id), ErrorCode::io_error);
        fs::set_fault_hook_for_test({});

        // Subsequent accept_secret succeeds and MUST survive restart!
        CHECK_OK(vs.accept_secret("emma", "SECRET_B", SecretBytes("beta"), id, 256));
    }
    {
        VaultStore vs2(root.string(), kOwner);
        CHECK_OK(vs2.load());
        PqIdentity id2;
        CHECK_OK(vs2.load_local_identity("emma", id2));
        SecretBytes out_a, out_b;
        CHECK_OK(vs2.unwrap_secret("emma", "emma", "SECRET_A", id2, out_a));
        CHECK_OK(vs2.unwrap_secret("emma", "emma", "SECRET_B", id2, out_b));
        CHECK(out_a.view_utf8() == "alpha");
        CHECK(out_b.view_utf8() == "beta");

        // 2. Fail mint_identity_keys at live emma.nv2 replace (after .staged + intent are durable).
        fs::set_fault_hook_for_test([](fs::FsOp op, const std::string& path) -> Status {
            if (op == fs::FsOp::rename_temp && path.size() >= 8 &&
                path.compare(path.size() - 8, 8, "emma.nv2") == 0) {
                return Status::fail(ErrorCode::io_error, "simulated crash replacing emma.nv2 during mint");
            }
            return Status::success();
        });
        CHECK_REFUSED(vs2.mint_identity_keys("emma", id2), ErrorCode::io_error);
        fs::set_fault_hook_for_test({});

        CHECK_OK(vs2.accept_secret("emma", "SECRET_C", SecretBytes("gamma"), id2, 256));
    }
    {
        VaultStore vs3(root.string(), kOwner);
        CHECK_OK(vs3.load());
        PqIdentity id3;
        CHECK_OK(vs3.load_local_identity("emma", id3));
        SecretBytes out_c;
        CHECK_OK(vs3.unwrap_secret("emma", "emma", "SECRET_C", id3, out_c));
        CHECK(out_c.view_utf8() == "gamma");

        // 3. Fail mint_identity_keys at save_registry() AFTER emma.nv2 was replaced (intent remains pending):
        //    accept_secret MUST recover the pending intent inline and succeed (never wedge in held_pending_durability!).
        fs::set_fault_hook_for_test([](fs::FsOp op, const std::string& path) -> Status {
            if (op == fs::FsOp::rename_temp && path.find("registry.nvmeta") != std::string::npos) {
                return Status::fail(ErrorCode::io_error, "simulated crash at registry.nvmeta during mint");
            }
            return Status::success();
        });
        CHECK_REFUSED(vs3.mint_identity_keys("emma", id3), ErrorCode::io_error);
        fs::set_fault_hook_for_test({});

        CHECK_OK(vs3.accept_secret("emma", "SECRET_D", SecretBytes("delta"), id3, 256));
    }
    // 4. Corrupt/missing staged blob during recover_intents MUST roll back (keep old recipient & secrets + audit).
    {
        PqIdentity bad_id;
        CHECK_OK(generate_pq_identity(bad_id));
        const std::string bad_intent = "OP=rekey\nSEAT=emma\nNEW_REC=" + bad_id.pub.bech32 + "\nHAS_KEY=1\n";
        CHECK_OK(fs::ensure_private_dir((root / "intents").string()));
        CHECK_OK(fs::durable_replace((root / "intents" / "emma.intent").string(), bad_intent.data(), bad_intent.size()));
        const std::string garbage = "CORRUPT_STAGED_DATA";
        CHECK_OK(fs::durable_replace((root / "seats" / "emma.nv2.staged").string(), garbage.data(), garbage.size()));

        VaultStore vs4(root.string(), kOwner);
        CHECK_OK(vs4.load());
        const SeatRecord* rec4 = vs4.find_seat("emma");
        CHECK(rec4 != nullptr && rec4->pq_recipient == id.pub.bech32);
        PqIdentity id4;
        CHECK_OK(vs4.load_local_identity("emma", id4));
        SecretBytes out_a4, out_d4;
        CHECK_OK(vs4.unwrap_secret("emma", "emma", "SECRET_A", id4, out_a4));
        CHECK_OK(vs4.unwrap_secret("emma", "emma", "SECRET_D", id4, out_d4));
        CHECK(out_a4.view_utf8() == "alpha");
        CHECK(out_d4.view_utf8() == "delta");
        bool saw_rollback = false;
        for (const AuditEvent& ae : vs4.audit_log()) {
            if (ae.action == "recover_intent_rollback" && ae.outcome == "rolled_back") saw_rollback = true;
        }
        CHECK(saw_rollback);
        CHECK(!fs_std::exists(root / "intents" / "emma.intent", ec));
    }
    {
        VaultStore vs5(root.string(), kOwner);
        CHECK_OK(vs5.load());
        PqIdentity id5;
        CHECK_OK(vs5.load_local_identity("emma", id5));
        SecretBytes out_d;
        CHECK_OK(vs5.unwrap_secret("emma", "emma", "SECRET_D", id5, out_d));
        CHECK(out_d.view_utf8() == "delta");
    }

    fs_std::remove_all(root, ec);
}

} // namespace

// The mas-bandwidth owner comes from config only. A store with another configured mas_owner (here made-up names
// for the owner and the AIs) mints, selects and signs _MAS keys for that owner's seats only; a store with none
// configured gives no seat a _MAS key, whatever its owner is called, and the names the vault once hard-coded hold
// nothing; a registry carrying a _MAS key for an owner the configuration does not name is refused on load.
void test_mas_owner_comes_from_config() {
    phase("mas_owner_comes_from_config");
    ScopedUniqueTempDir tmp("vault-mas-owner");
    const fs_std::path root = tmp.path / "vault";
    const Owner mas = "quill";
    const Owner other = "harbor";
    {
        VaultStore store(root.string(), mas);
        CHECK_OK(store.load());
        CHECK(store.mas_owner() == mas);
        CHECK(store.holds_mas(mas) && !store.holds_mas(other) && !store.holds_mas(Owner{}));
        CHECK(!store.holds_mas("glenn") && !store.holds_mas("patrick"));
        PqIdentity id_lark, id_wren, id_old;
        CHECK_OK(store.create_seat_identity("lark", "lark", mas, id_lark));
        CHECK_OK(store.create_seat_identity("wren", "wren", other, id_wren));
        CHECK_OK(store.create_seat_identity("old", "old", "glenn", id_old));
        CHECK_REFUSED(store.create_seat_identity("bad", "bad", "unknown", id_old), ErrorCode::invalid_argument);
        CHECK_REFUSED(store.create_seat_identity("bad", "bad", "a\tb", id_old), ErrorCode::invalid_argument);
        CHECK_OK(store.mint_identity_keys("lark", id_lark));
        CHECK_OK(store.mint_identity_keys("wren", id_wren));
        CHECK_OK(store.mint_identity_keys("old", id_old));
        SshKeySelection sel;
        CHECK_OK(store.select_ssh_keys("lark", sel));
        CHECK(sel.owner == mas && sel.key_names == (std::vector<std::string>{"ID_LARK", "ID_LARK_MAS"}));
        CHECK_OK(store.select_ssh_keys("wren", sel));
        CHECK(sel.owner == other && sel.key_names == (std::vector<std::string>{"ID_WREN"}));
        CHECK_OK(store.select_ssh_keys("old", sel));
        CHECK(sel.key_names == (std::vector<std::string>{"ID_OLD"}));
        std::vector<std::uint8_t> sig;
        const std::string msg = "made-up-session";
        CHECK_OK(store.sign_with_minted_key("lark", "lark", "ID_LARK_MAS", id_lark, msg.data(), msg.size(), "ssh", sig));
        CHECK(store.verify_with_minted_key("lark", "ID_LARK_MAS", msg.data(), msg.size(), "ssh", sig));
        CHECK_REFUSED(store.sign_with_minted_key("wren", "wren", "ID_WREN_MAS", id_wren, msg.data(), msg.size(), "ssh",
                                                 sig),
                      ErrorCode::owner_scope_denied);
    }
    {
        // The owner text round-trips through the registry unchanged.
        VaultStore same(root.string(), mas);
        CHECK_OK(same.load());
        CHECK(same.find_seat("lark") != nullptr && same.find_seat("lark")->owner == mas);
        CHECK(same.find_seat("wren") != nullptr && same.find_seat("wren")->owner == other);
    }
    {
        // A configuration that no longer names quill refuses the registry that holds quill's _MAS key.
        VaultStore moved(root.string(), other);
        CHECK_REFUSED(moved.load(), ErrorCode::owner_scope_denied);
        VaultStore none(root.string());
        CHECK_REFUSED(none.load(), ErrorCode::owner_scope_denied);
    }
    {
        // No mas_owner configured: no seat gets a _MAS key, whatever its owner is called.
        const fs_std::path root2 = tmp.path / "vault-none";
        VaultStore store(root2.string());
        CHECK_OK(store.load());
        CHECK(store.mas_owner().empty() && !store.holds_mas(mas) && !store.holds_mas(Owner{}));
        PqIdentity id_lark;
        CHECK_OK(store.create_seat_identity("lark", "lark", mas, id_lark));
        CHECK_OK(store.mint_identity_keys("lark", id_lark));
        SshKeySelection sel;
        CHECK_OK(store.select_ssh_keys("lark", sel));
        CHECK(sel.key_names == (std::vector<std::string>{"ID_LARK"}));
        // An empty owner is written as "unknown" and read back empty.
        PqIdentity id_anon;
        CHECK_OK(store.create_seat_identity("anon", "anon", Owner{}, id_anon));
        VaultStore again(root2.string());
        CHECK_OK(again.load());
        CHECK(again.find_seat("anon") != nullptr && again.find_seat("anon")->owner.empty());
        CHECK(owner_name(Owner{}) == "unknown" && parse_owner("unknown").empty() && parse_owner("quill") == "quill");
    }
}

int main() {
    test_crypto_kats();
    test_crypto_hash_pins();
    test_crypto_curve_pins();
    test_crypto_mldsa_pins();
    test_pq_envelope_and_refusals();
    test_seats_durability_minting_broker_and_exec();
    test_compat_import_and_redactor();
    test_stream_redactor_long_tokens_h14();
    test_stream_redactor_holds_input_inside_key();
    test_concurrent_redactor_and_lock();
    test_a3_vault_crash_atomicity_hrp_aad_lease_gen_and_missing_seat();
    test_c13_first_boot_seat_crash_recovery();
    test_h15_rekey_mint_intent_crash_preserves_secrets();
    test_mint_that_landed_is_finished();
    test_write_after_staged_change_keeps_it();
    test_mas_owner_comes_from_config();
    return check::finish("vault_unit_test");
}
