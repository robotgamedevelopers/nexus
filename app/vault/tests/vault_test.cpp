#include "nexus/vault/compat.h"
#include "nexus/vault/crypto.h"
#include "nexus/vault/format.h"
#include "nexus/vault/fs.h"
#include "nexus/vault/redactor.h"
#include "nexus/vault/vault.h"
#include "check.h"

#include <algorithm>
#include <array>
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

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

bool contains(std::string_view hay, std::string_view needle) {
    return hay.find(needle) != std::string_view::npos;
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

        // Invalid encapsulation key with coefficient >= q = 3329 MUST be rejected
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

    VaultStore store(root.string());
    CHECK_OK(store.load());

    PqIdentity id_rec, id_admin, id_emma, id_alice, id_stranger;
    CHECK_OK(generate_pq_identity(id_rec));
    CHECK_OK(generate_pq_identity(id_stranger));
    CHECK_OK(store.set_recovery_recipient(id_rec.pub.bech32));
    CHECK_OK(store.create_seat_identity("admin", "rowan", Owner::glenn, id_admin, true, false));
    CHECK_OK(store.create_seat_identity("emma", "emma", Owner::glenn, id_emma, false, false));
    CHECK_OK(store.create_seat_identity("alice", "alice", Owner::patrick, id_alice, false, false));

    // One seat per AI & unique recipient checks
    CHECK_REFUSED(store.register_seat("emma2", "emma", Owner::glenn, id_stranger.pub.bech32),
                  ErrorCode::duplicate_seat);
    CHECK_REFUSED(store.register_seat("bob", "bob", Owner::patrick, id_emma.pub.bech32),
                  ErrorCode::duplicate_recipient);
    CHECK_REFUSED(store.register_seat("recovery", "rec", Owner::glenn, id_stranger.pub.bech32),
                  ErrorCode::invalid_argument);
    CHECK_REFUSED(store.register_seat("bob", "bob", Owner::glenn, "age1invalidclassic"),
                  ErrorCode::classical_recipient_refused);
    CHECK_REFUSED(store.register_seat("bob", "bob", Owner::glenn, "nxpq1invalidchecksum"),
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

    VaultStore reloaded(root.string());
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
    CHECK(sel_emma.owner == Owner::glenn);
    CHECK(sel_emma.key_names == (std::vector<std::string>{"ID_EMMA", "ID_EMMA_MAS"}));

    CHECK_OK(reloaded.select_ssh_keys("alice", sel_alice));
    CHECK(sel_alice.owner == Owner::patrick);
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

    VaultStore store(root.string());
    CHECK_OK(store.load());
    PqIdentity id_emma;
    CHECK_OK(store.create_seat_identity("emma", "emma", Owner::glenn, id_emma));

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
    CHECK_OK(compat::import_sops_classic(sops_yaml, age_sk_str, sops_entries));
    CHECK(sops_entries.at("LEGACY_PAT").view_utf8() == leg_val);

    // Tampered SOPS MAC must be refused loudly
    std::string bad_sops = sops_yaml;
    auto mpos = bad_sops.find("LEGACY_PAT:");
    CHECK(mpos != std::string::npos);
    // Flip a character in lastmodified AAD so mac fails
    bad_sops[bad_sops.find("2026-12-06") + 9] = '7';
    std::map<std::string, SecretBytes> bad_entries;
    CHECK_REFUSED(compat::import_sops_classic(bad_sops, age_sk_str, bad_entries), ErrorCode::tampered_or_corrupt);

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
        CHECK_REFUSED(compat::import_sops_classic(no_mac, age_sk_str, bad_entries), ErrorCode::tampered_or_corrupt);
        CHECK(bad_entries.empty());
        CHECK_REFUSED(compat::import_sops_classic(no_lm, age_sk_str, bad_entries), ErrorCode::tampered_or_corrupt);
        CHECK(bad_entries.empty());
        CHECK_REFUSED(compat::import_sops_classic(no_both, age_sk_str, bad_entries), ErrorCode::tampered_or_corrupt);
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
        CHECK(fed({"7Q", "7Q7"}) == "<PIN>");  // two that overlap are hidden together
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


// Text that is no secret comes through whole, wherever its pieces are cut and whatever part of it is held back. A
// registered secret that begins as the text ends makes the redactor hold that end back; a secret redacted earlier in the
// same piece must not make it take the rest of the word before it for the rest of a secret, and drop it. Keys are random
// bytes, so a key that begins "e\n" is one in 65,536: each needle here is such a key, made on purpose.
void test_stream_redactor_keeps_text_beside_a_held_prefix() {
    phase("stream_redactor_keeps_text_beside_a_held_prefix");
    const std::string secret = "mk_live_post_open_secret_443322";
    const std::string text = "live " + secret + " done\nall of it\n";
    std::size_t lost = 0;
    std::string first_lost;
    const std::size_t after = text.find(" done");
    for (std::size_t from = after; from < text.size(); ++from) {
        for (std::size_t len = 1; from + len <= text.size(); ++len) {
            Redactor red;
            red.add_secret_view("LIVE", secret);
            red.add_secret_view("HELD", text.substr(from, len) + "\x01held-key-tail");
            const std::string want = "live <LIVE> done\nall of it\n";
            CHECK(red.scrub(text) == want);
            for (std::size_t cut = 0; cut <= text.size(); ++cut) {
                StreamRedactor sr(red);
                std::string out = sr.feed(std::string_view(text).substr(0, cut));
                out += sr.feed(std::string_view(text).substr(cut));
                out += sr.finish();
                if (out != want && ++lost == 1) first_lost = out;
            }
        }
    }
    if (lost != 0) std::fprintf(stderr, "%zu streams differ; the first gave: %s\n", lost, first_lost.c_str());
    CHECK(lost == 0);

    // What the rule is for still holds: the rest of a token whose beginning was redacted is dropped, also when an
    // ordinary long token follows an earlier secret in the same piece.
    Redactor red;
    red.add_secret_view("LIVE", secret);
    StreamRedactor sr(red);
    std::string out = sr.feed(secret + " sk-ant-" + std::string(20000, 'Q'));
    out += sr.feed(std::string(500, 'Q') + " after");
    out += sr.finish();
    CHECK(!contains(out, "QQQQQQQQQQQQQQQQQQQQ"));
    CHECK(contains(out, "<LIVE> ") && contains(out, " after"));
}

// A stream gives what one scrub of the whole text gives, wherever the text is cut in two and also byte by byte: the point
// up to which the redactor lets text go never falls inside a secret that is already there whole.
void test_stream_redactor_never_cuts_a_whole_secret() {
    phase("stream_redactor_never_cuts_a_whole_secret");
    struct Case {
        const char* name;
        std::vector<std::string> secrets;
        std::string text;
    };
    const std::string held = "\x01held-key-tail";
    const std::vector<Case> cases = {
        {"a secret whose end alone looks like a token", {"p@ss!word-one"}, "login p@ss!word-one"},
        {"the same with text after it", {"p@ss!word-one"}, "login p@ss!word-one then more\n"},
        {"a secret of several words", {"correct horse battery"}, "say correct horse battery"},
        {"a key begins as a secret ends", {"mk_live_secret_322", "2\n" + held}, "live mk_live_secret_322\nnext\n"},
        {"secrets that overlap in turn", {"one two three", "three four five", "five six" + held}, "x one two three four five six"},
        {"a key begins as an AWS key ends", {"E\n" + held}, "id AKIAIOSFODNN7EXAMPLE\nnext\n"},
        {"a key begins as a Google key ends", {"6\n" + held}, "id AIza" + std::string(34, 'b') + "6\nnext\n"},
        {"a key begins between Bearer and its token", {" q" + held}, "Authorization: Bearer qwertyuiop\nnext\n"},
        {"a private key in JSON", {"unused-secret"},
         "{\"k\":\"-----BEGIN PRIVATE KEY-----\\nMIIEabcd\\nQUJD\\n-----END PRIVATE KEY-----\\n\",\"x\":1}\n"},
        {"the same with carriage returns", {"unused-secret"},
         "{\"k\":\"-----BEGIN PRIVATE KEY-----\\r\\nMIIEabcd\\r\\n-----END PRIVATE KEY-----\\r\\n\"}\n"},
        {"a private key in lines", {"unused-secret"},
         "k:\n-----BEGIN PRIVATE KEY-----\nMIIEabcd\nQUJD\n-----END PRIVATE KEY-----\nnext\n"},
        {"several spaces after Bearer", {"unused-secret"}, "Authorization: Bearer   qwertyuiop\nnext\n"},
        {"a key begins inside a URL's host", {"h\n" + held}, "get https://user:hunter22@h\nnext\n"},
    };
    for (const Case& c : cases) {
        Redactor red;
        for (std::size_t i = 0; i < c.secrets.size(); ++i) red.add_secret_view("S" + std::to_string(i), c.secrets[i]);
        const std::string want = red.scrub(c.text);
        CHECK(want != c.text);
        std::size_t differ = 0;
        std::string first;
        auto check = [&](std::size_t cut, const std::string& got) {
            if (got != want && ++differ == 1) first = "cut at " + std::to_string(cut) + ": " + got;
        };
        for (std::size_t cut = 0; cut <= c.text.size(); ++cut) {
            StreamRedactor sr(red);
            std::string out = sr.feed(std::string_view(c.text).substr(0, cut));
            out += sr.feed(std::string_view(c.text).substr(cut));
            out += sr.finish();
            check(cut, out);
        }
        StreamRedactor sr(red);
        std::string out;
        for (const char& ch : c.text) out += sr.feed(std::string_view(&ch, 1));
        out += sr.finish();
        check(c.text.size() + 1, out);
        if (differ != 0) std::fprintf(stderr, "%s: %zu streams differ; the first gave: %s\n", c.name, differ, first.c_str());
        CHECK(differ == 0);
    }

    // Nor does it keep back more than it must: a word that has ended is shown at once, though a key begins as the piece
    // ends. Text that streams to a person must not come one piece late.
    for (const std::string end : {" ", "\n", "!"}) {
        Redactor red;
        red.add_secret_view("HELD", end + held);
        StreamRedactor sr(red);
        CHECK(sr.feed("hello there" + end) == "hello there");
        CHECK(sr.feed("here ") == end + "here" + (end == " " ? "" : " "));
        CHECK(sr.finish() == (end == " " ? " " : ""));
    }

    // Around the longest token held (16384), where a full buffer is let go: never with the beginning of a secret in it.
    const std::string secret = "p@ss!word-one";
    for (std::size_t fill = 16384 - 24; fill <= 16384 + 8; ++fill) {
        Redactor red;
        red.add_secret_view("S", secret);
        {
            StreamRedactor sr(red);
            std::string out = sr.feed(std::string(fill, 'A') + "-----BEGIN ");
            out += sr.feed("RSA PRIVATE KEY-----\nMIIEkeybody\n-----END RSA PRIVATE KEY-----\n");
            out += sr.finish();
            CHECK(!contains(out, "MIIEkeybody"));
        }
        for (std::size_t cut = 1; cut < secret.size(); ++cut) {
            StreamRedactor sr(red);
            std::string out = sr.feed(std::string(fill, 'x') + secret.substr(0, cut));
            out += sr.feed(secret.substr(cut) + " after");
            out += sr.finish();
            CHECK(!contains(out, "ss!word") && contains(out, " after"));
        }
        StreamRedactor sr(red);
        std::string out = sr.feed(secret + std::string(fill, 'Q') + "/sk-ant-ab");
        out += sr.feed("cdefghijkl after");
        out += sr.finish();
        CHECK(!contains(out, "p@ss") && !contains(out, "cdefgh") && contains(out, " after"));
    }

    // A secret that repeats over itself, longer than anything held.
    Redactor red;
    red.add_secret_view("S", "!!!!!!");
    StreamRedactor sr(red);
    std::string out;
    for (int i = 0; i < 40; ++i) out += sr.feed(std::string(1000, '!'));
    CHECK(out == "<S>" && sr.holds_input());  // named at once; only the end, which may go on, is held
    out += sr.finish() + "|";
    CHECK(!contains(out, "!!!!!!") && contains(out, "<S>"));

    // A private key that never ends, in pieces that each end inside a line: its body is dropped as it comes, not kept.
    StreamRedactor endless(red);
    out = endless.feed("-----BEGIN PRIVATE KEY-----\n");
    std::string piece;
    while (piece.size() < 4096) piece += "MIIEabcdMIIEabcd\n";
    piece += "MIIE";
    for (int i = 0; i < 64; ++i) out += endless.feed(piece);
    CHECK(out == "[REDACTED:PRIVATE_KEY]");
    out += endless.feed("\nplain words, all good\n");
    out += endless.finish();
    CHECK(!contains(out, "MIIE") && contains(out, "plain words, all good"));

    // A line that begins as the END marker does and cannot become one is text.
    CHECK(contains(red.scrub("-----BEGIN PRIVATE KEY-----\nMIIEabcd\n-----END of report, all good"), "-----END of report, all good"));
}

// Random texts made of what redaction can get wrong, cut anywhere. Two judges that share no code with the scanner: the
// generator, which knows each secret it wrote, and for registered values a search of the whole text at every place.
void test_stream_redactor_random_against_the_whole_text() {
    phase("stream_redactor_random_against_the_whole_text");
    std::uint64_t state = 0x9E3779B97F4A7C15ull;
    const auto next = [&state](std::size_t n) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<std::size_t>(state % n);
    };
    const std::vector<std::string> values = {"p@ss!word-one", "correct horse battery", "battery staple", "7Q7x7Q7",
                                             "\n\x01line-key", "e\n\x02key", " q\x03key", "one\ntwo\nthree", "word-one more"};
    const std::vector<std::string> lures = {"-----BEGIN ", "-----", "--", "Bearer", "basic", "https://", "://", "eyJ", "sk-ant-",
                                            "p@ss!", "correct horse", "7Q7x", "\\", "\\r", "\r", "one\ntwo\n", "AKIA", "M", "-----END "};
    const std::vector<std::string> seps = {" ", "\n", "\"", "\\n", ", ", "=", "/", "(", "\r\n"};
    std::size_t differ = 0, seen = 0, lost = 0;
    std::string first;
    for (std::size_t round = 0; round < 6000; ++round) {
        Redactor red;
        std::vector<std::string> used;
        for (const auto& v : values) {
            if (next(2) == 0) continue;
            used.push_back(v);
            red.add_secret_view("V" + std::to_string(used.size()), v);
        }
        const bool long_runs = round % 8 == 0;
        std::string text;
        std::vector<std::string> words;
        bool keys = false, plain_only = round % 5 == 0;
        for (std::size_t n = 1 + next(9); n > 0; --n) {
            const std::size_t kind = plain_only ? 0 : next(long_runs ? 13 : 12);
            const std::string sep = seps[next(seps.size())];
            const std::string core = "CORE" + std::string(6 + next(20), 'z');
            if (kind <= 2) {
                words.push_back(" w" + std::to_string(n) + "k ");
                text += words.back();
            } else if (kind <= 4) {
                text += values[next(values.size())];
            } else if (kind == 5) {
                text += lures[next(lures.size())];
                keys = true;
            } else if (kind <= 7) {
                static const std::vector<std::string> brks = {"\n", "\r\n", "\r", "\\n", "\\r\\n", "\\\\n", "\\r", "`n", "<br>", " | ",
                                                              "\",\"", "\",\n    \"", "\\\",\\\""};
                static const std::vector<std::string> names = {"RSA PRIVATE KEY", "PGP PRIVATE KEY BLOCK", "PRIVATE KEY", "ML-DSA-65 PRIVATE KEY"};
                const std::size_t which = next(brks.size());
                const std::string brk = brks[which];
                const std::string name = names[next(names.size())];
                const bool list = which >= 10;  // a JSON list of the key's lines, each as long as a key's are
                const std::string line = list ? core + std::string(20, 'y') : core;
                const std::string indent = list ? "" : next(3) == 0 ? "  " : next(3) == 0 ? "> " : "";
                text += "-----BEGIN " + name + "-----" + brk;  // with no separator: whatever stands before must not eat it
                if (next(3) == 0) text += brk;                    // GnuPG's empty line
                for (std::size_t k = 1 + next(3); k > 0; --k) {
                    if (long_runs && which <= 6 && next(6) == 0) text += std::string(16384 - 6 + next(12), 'M') + brk;
                    text += indent + line + brk;
                }
                if (which > 6 || next(4) != 0) text += "-----END " + name + "-----";
                text += "\n.\n";
                keys = true;
            } else if (kind <= 10) {
                static const std::vector<std::string> begins = {"sk-ant-", "xoxb-1234567890", "github_pat_", "AGE-SECRET-KEY-1", "glpat-"};
                const std::size_t shape = next(4);
                // "=" and "/" are token characters: "Bearer x/Bearer <token>" has "x/Bearer" for its token, whole or cut.
                text += shape == 0 && (sep == "=" || sep == "/") ? " " : sep;
                if (shape == 0) text += "Bearer" + std::string(1 + next(3), ' ') + core;
                else if (shape == 1) text += "https://user:" + core + "@host";
                else if (shape == 2) text += "eyJabcdefgh.eyJabcdefghi." + core;
                else text += begins[next(begins.size())] + core;
                text += " ";
                keys = true;
            } else if (kind == 11) {
                static const std::vector<std::string> fronts = {"\x1b[32m", "\\u001b[1;31m", "\\u003c", "\\t"};
                if (next(3) == 0) text += sep + "https://ghp_" + core + ":x-oauth-basic@host ";
                else text += " " + fronts[next(fronts.size())] + "ghp_" + core + " ";
                keys = true;
            } else {
                static const std::vector<std::string> runs = {"A", "!", " ", "-", "a/", "\n"};
                static const std::vector<std::string> heads = {"", "https://", "sk-ant-", "Bearer ", "eyJ", "-----BEGIN ", "https://u:"};
                const std::string run = runs[next(runs.size())];
                text += " " + heads[next(heads.size())];
                for (const std::size_t end = text.size() + 16384 - 40 + next(80); text.size() < end;) text += run;
                keys = true;
            }
        }
        const std::string whole = red.scrub(text);
        const auto say = [&](const char* what, const std::string& got) {
            if (first.empty()) {
                first = std::string(what) + " in round " + std::to_string(round) + "\n  text: " + text.substr(0, 600) + "\n  its end: " + text.substr(text.size() - std::min<std::size_t>(text.size(), 200)) + "\n  whole: " +
                        whole.substr(0, 600) + "\n  got: " + got.substr(0, 600);
            }
        };
        for (const auto& w : words) {
            if (!long_runs && !contains(whole, w.substr(1, w.size() - 2))) { ++lost; say("a word lost", w); }
        }
        if (contains(whole, "CORE")) { ++seen; say("a shaped secret shown", whole); }
        for (const auto& v : used) {
            if (contains(whole, v)) { ++seen; say("a value shown", whole); }
        }
        if (!keys) {
            // Values only: the search says what stays.
            std::vector<bool> hidden(text.size(), false);
            for (const auto& v : used) {
                for (std::size_t at = text.find(v); at != std::string::npos; at = text.find(v, at + 1)) {
                    std::fill_n(hidden.begin() + static_cast<std::ptrdiff_t>(at), v.size(), true);
                }
            }
            std::string want, got;
            for (std::size_t k = 0; k < text.size(); ++k) {
                if (!hidden[k]) want += text[k];
            }
            for (std::size_t k = 0; k < whole.size(); ++k) {
                if (whole[k] == '<') k = whole.find('>', k);
                else got += whole[k];
            }
            if (got != want) { ++lost; say("text lost or shown", got); }
        }
        const std::size_t ways = text.size() < 600 ? 5 : 3;
        for (std::size_t way = 0; way < ways; ++way) {
            StreamRedactor sr(red);
            std::string out;
            std::size_t marks = 0, told = 0;
            const std::size_t most = way == 0 ? (text.size() < 600 ? 1 : 4096) : way == 1 ? text.size() + 1 : 1 + next(way == 2 ? 9000 : 40);
            for (std::size_t at = 0; at < text.size();) {
                const std::size_t len = std::min(text.size() - at, way == 0 ? most : 1 + next(most));
                const std::string piece = sr.feed(std::string_view(text).substr(at, len));
                for (const std::size_t cut : sr.take_cuts()) told += cut <= piece.size();
                out += piece;
                at += len;
                marks += sr.mark_cut();
            }
            const std::string end = sr.finish();
            for (const std::size_t cut : sr.take_cuts()) told += cut <= end.size();
            out += end;
            if (told != marks) { ++differ; say("a mark told never or twice", out); }
            if (out != whole) { ++differ; say("a stream differs", out); }
        }
    }
    if (!first.empty()) std::fprintf(stderr, "%s\n", first.c_str());
    CHECK(differ == 0);
    CHECK(seen == 0);
    CHECK(lost == 0);

    // A key's marker in ordinary text takes the marker, not the text: a long reply in one line keeps all the rest.
    {
        Redactor plain;
        const std::string rest = " here\"},{\"text\":\"" + std::string(20000, 'r') + "\"},{\"last\":true}]}";
        const std::string front = "{\"notes\":[{\"text\":\"use ";
        CHECK(plain.scrub(front + "-----BEGIN PRIVATE KEY-----" + rest) == front + "[REDACTED:PRIVATE_KEY]" + rest);
        for (const std::string mark : {"-----BEGIN ", "-----BEGIN RSA", "-----BEGIN CERTIFICATE-----", "-----BEGIN PRIVATE KEY", "-----END PRIVATE KEY-----"}) {
            CHECK(plain.scrub(front + mark + rest) == front + mark + rest);
        }
        // A key in one line: spaces for its line breaks, or no end but the quote after it.
        CHECK(plain.scrub("K=-----BEGIN PRIVATE KEY----- MIIEabcdMIIEabcdMIIEabcdMIIE QUJD= -----END PRIVATE KEY----- on") ==
              "K=[REDACTED:PRIVATE_KEY] on");
        CHECK(plain.scrub("{\"k\":\"-----BEGIN PRIVATE KEY-----MIIEabcdMIIEabcdMIIEabcdMIIE\",\"n\":1}") ==
              "{\"k\":\"[REDACTED:PRIVATE_KEY]\",\"n\":1}");
    }
    // A body line that ends about where a look ahead does (16384), with each kind of break: the lines after it stay hidden.
    for (std::size_t len = 16384 - 8; len <= 16384 + 6; ++len) {
        for (const std::string brk : {"\n", "\r\n", "\r", "\\n", "\\r\\n", "\\\\n"}) {
            Redactor plain;
            const std::string text = "-----BEGIN PRIVATE KEY-----" + brk + std::string(len, 'M') + brk + "MIIEsecond" + brk + "it ends.";
            const std::string got = plain.scrub(text);
            CHECK(got == "[REDACTED:PRIVATE_KEY]it ends.");
            if (contains(got, "MIIE") || got.size() > 40) std::fprintf(stderr, "a line of %zu and %s: %s\n", len, text.substr(27, brk.size()).c_str(), got.substr(0, 90).c_str());
        }
    }
    {
        Redactor plain;
        const std::string reply = "{\"a\":\"-----BEGIN PRIVATE KEY-----\\nVersion: 1\"},{\"b\":\"two\\nlines\"}]}";
        const std::string kept = plain.scrub(reply);
        CHECK(contains(kept, "Version: 1\"},{\"b\":\"two\\nlines\"}]}"));
    }
    // An xAI key, whole and cut anywhere, and names that begin as one does.
    {
        Redactor plain;
        const std::string text = "XAI_API_KEY=xai-" + std::string(80, 'k') + " for xai-grok-releases and xai-grok-code-fast-1-0825-preview.";
        const std::string want = "XAI_API_KEY=[REDACTED:API_KEY] for xai-grok-releases and xai-grok-code-fast-1-0825-preview.";
        CHECK(plain.scrub(text) == want);
        std::size_t differ = 0;
        for (std::size_t cut = 0; cut <= text.size(); ++cut) {
            StreamRedactor sr(plain);
            std::string out = sr.feed(std::string_view(text).substr(0, cut));
            out += sr.feed(std::string_view(text).substr(cut));
            out += sr.finish();
            differ += out != want;
        }
        CHECK(differ == 0);
    }
    // A key as a JSON list of its lines, cut anywhere; a list that only names the marker keeps its other items.
    for (const std::string sep : {"\",\"", "\", \"", "\",\n  \"", "\\\",\\\"", "\\n\",\""}) {
        Redactor plain;
        const std::string body(64, 'M');
        const std::string key = "-----BEGIN PGP PRIVATE KEY BLOCK-----" + sep + sep + body + sep + body + sep + "QUJD=" + sep + "-----END PGP PRIVATE KEY BLOCK-----";
        const std::string text = "[\"a" + sep + key + sep + "after\"]";
        const std::string want = "[\"a" + sep + "[REDACTED:PRIVATE_KEY]" + sep + "after\"]";
        CHECK(plain.scrub(text) == want);
        std::size_t differ = 0;
        for (std::size_t cut = 0; cut <= text.size(); ++cut) {
            StreamRedactor sr(plain);
            std::string out = sr.feed(std::string_view(text).substr(0, cut));
            out += sr.feed(std::string_view(text).substr(cut));
            out += sr.finish();
            differ += out != want;
        }
        CHECK(differ == 0);
        const std::string named = "[\"-----BEGIN PRIVATE KEY-----" + sep + "a second note" + sep + "word" + sep + "third\"]";
        const std::string kept = sep.substr(sep.compare(0, 2, "\\n") == 0 ? 2 : 0);  // a marker's own line break goes with it
        CHECK(plain.scrub(named) == "[\"[REDACTED:PRIVATE_KEY]" + kept + "a second note" + sep + "word" + sep + "third\"]");
    }
    {
        Redactor plain;
        CHECK(plain.scrub("{\"text\":\"-----BEGIN PRIVATE KEY-----\",\"someVeryLongPropertyNameOfMore\":5}") ==
              "{\"text\":\"[REDACTED:PRIVATE_KEY]\",\"someVeryLongPropertyNameOfMore\":5}");
        CHECK(contains(plain.scrub("\"k\": \"-----BEGIN PRIVATE KEY-----\\nVersion: 1\"\n}"), "Version: 1\"\n}"));
        CHECK(!contains(plain.scrub("-----BEGIN PGP PRIVATE KEY BLOCK-----\nComment: \"mine\"\n\nlQOYsecret\n"), "lQOYsecret"));
    }
    // Texts made to be read again from every place, 4 MB each: a scan that did so would not end within this test's time.
    for (const std::string again : {"Bearer ", "basic Bearer  ", "-----BEGIN ", "-----BEGIN A", "ab://x:", "eyJabcdefgh.", "Mabcdefghijklmnopqrstuvwx.",
                                    "-", "\\u001b[", "sk-ant-/", "> ", "age-secret-key-", "\\", "-----BEGIN PRIVATE KEY-----", "-----BEGIN PRIVATE KEY----- x",
                                    "-----END ", "-----BEGIN PRIVATE KEY----- -----END ", "- ", "version:", "\",\"", "-----BEGIN PRIVATE KEY-----\",\""}) {
        Redactor plain;
        plain.add_secret_view("V", "Bearer Bearer Bearer x");
        std::string text = "-----BEGIN PRIVATE KEY-----\n";
        while (text.size() < (std::size_t{4} << 20)) {
            for (const std::size_t end = text.size() + 16000; text.size() < end;) text += again;
            text += "\n";
        }
        StreamRedactor sr(plain);
        std::string out;
        for (std::size_t at = 0; at < text.size(); at += 65536) out += sr.feed(std::string_view(text).substr(at, 65536));
        out += sr.finish();
        CHECK(out == plain.scrub(text));
    }

    // A mark falls where the input before it ended, also when both passes hold.
    Redactor red;
    red.add_secret_view("V", "p@ss!word-one");
    StreamRedactor sr(red);
    std::string out = sr.feed("plain p@s");
    CHECK(out == "plain " && sr.mark_cut());
    out = sr.feed("t -- and");
    CHECK(out == "p@st -- and" && sr.take_cuts() == std::vector<std::size_t>{3});
    CHECK(!sr.mark_cut());
    CHECK(sr.feed(" p@ss!wo").compare(" ") == 0 && sr.mark_cut());
    CHECK(sr.feed("rd-one sk-an") == "<V> " && sr.take_cuts() == std::vector<std::size_t>{3} && sr.mark_cut());
    CHECK(sr.finish() == "sk-an" && sr.take_cuts() == std::vector<std::size_t>{5});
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

    VaultStore store(root.string());
    CHECK_OK(store.load());
    PqIdentity id1, id2;
    CHECK_OK(store.create_seat_identity("emma", "emma", Owner::glenn, id1, true, false));
    CHECK_OK(store.accept_secret("emma", "API_TOKEN", SecretBytes("super-secret-value-a3"), id1, 256));

    // 2. Exclusive registry.lock in save_registry(): busy lock refuses concurrent registry mutation.
    {
        fs::SlotLock held_reg;
        CHECK_OK(fs::SlotLock::acquire((root / "registry.lock").string(), held_reg));
        PqIdentity bob_id;
        CHECK_OK(generate_pq_identity(bob_id));
        CHECK_REFUSED(store.register_seat("bob", "bob", Owner::patrick, bob_id.pub.bech32), ErrorCode::lock_busy);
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
        VaultStore after_abort(root.string());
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
        VaultStore recovered(root.string());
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
        VaultStore mstore(root.string());
        CHECK_OK(mstore.load());
        fs::set_fault_hook_for_test([](fs::FsOp op, const std::string& path) -> Status {
            if (op == fs::FsOp::rename_temp && path.find("registry.nvmeta") != std::string::npos) {
                return Status::fail(ErrorCode::io_error, "crash mid-mint before registry rename");
            }
            return Status::success();
        });
        CHECK_REFUSED(mstore.mint_identity_keys("emma", id2), ErrorCode::io_error);
        fs::set_fault_hook_for_test({});

        VaultStore mrec(root.string());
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
        VaultStore store(root.string());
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
        CHECK_REFUSED(store.create_seat_identity("server", "server", Owner::glenn, id, true, true), ErrorCode::io_error);
        fs::set_fault_hook_for_test({});
        // C13 invariant: registry must never be committed before the seat's key file is durable!
        CHECK(!registry_existed_before_key);
    }

    // (b) Crash after keys/server.nxkey & seats/server.nv2 are durable, before registry.nvmeta commit:
    //     next boot must find server unregistered and cleanly recreate & open it!
    fs_std::remove_all(root, ec);
    {
        VaultStore boot1(root.string());
        CHECK_OK(boot1.load());
        fs::set_fault_hook_for_test([](fs::FsOp op, const std::string& path) -> Status {
            if (op == fs::FsOp::rename_temp && path.find("registry.nvmeta") != std::string::npos) {
                return Status::fail(ErrorCode::io_error, "simulated crash before registry.nvmeta commit");
            }
            return Status::success();
        });
        PqIdentity id1;
        CHECK_REFUSED(boot1.create_seat_identity("server", "server", Owner::glenn, id1, true, true), ErrorCode::io_error);
        fs::set_fault_hook_for_test({});
    }
    {
        VaultStore boot2(root.string());
        CHECK_OK(boot2.load());
        CHECK(boot2.find_seat("server") == nullptr);
        PqIdentity id2;
        CHECK_OK(boot2.create_seat_identity("server", "server", Owner::glenn, id2, true, true));

        VaultStore boot3(root.string());
        CHECK_OK(boot3.load());
        CHECK(boot3.find_seat("server") != nullptr);
        PqIdentity id3;
        CHECK_OK(boot3.load_local_identity("server", id3));
        CHECK(id3.pub.bech32 == id2.pub.bech32);
    }

    fs_std::remove_all(root, ec);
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
        VaultStore vs(root.string());
        CHECK_OK(vs.load());
        CHECK_OK(vs.create_seat_identity("emma", "emma", Owner::glenn, id, true, true));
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
        VaultStore vs2(root.string());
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
        VaultStore vs3(root.string());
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

        VaultStore vs4(root.string());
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
        VaultStore vs5(root.string());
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

int main() {
    test_crypto_kats();
    test_pq_envelope_and_refusals();
    test_seats_durability_minting_broker_and_exec();
    test_compat_import_and_redactor();
    test_stream_redactor_keeps_text_beside_a_held_prefix();
    test_stream_redactor_never_cuts_a_whole_secret();
    test_stream_redactor_random_against_the_whole_text();
    test_stream_redactor_long_tokens_h14();
    test_stream_redactor_holds_input_inside_key();
    test_concurrent_redactor_and_lock();
    test_a3_vault_crash_atomicity_hrp_aad_lease_gen_and_missing_seat();
    test_c13_first_boot_seat_crash_recovery();
    test_h15_rekey_mint_intent_crash_preserves_secrets();
    return check::finish("vault_unit_test");
}
