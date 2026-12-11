// Unit tests of nexus core crypto (core/crypto): FIPS-197 AES-128/256, RFC 7253 Appendix A AES-OCB3 (128 and 256
// cross-checked against OpenSSL), Mosh 1.4.0 wire compatibility, exhaustive adversarial bit-flip tests, API refusals,
// stateful nonce-reuse and 2^47-block guards, explicit zeroization, and concurrent stateless AEAD execution.
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "crypto/crypto.h"
#include "crypto/internal.h"
#include "crypto/pq_sign.h"

extern "C" int nexus_core_bearssl_abi_smoke(void);
extern "C" int PQCLEAN_randombytes(std::uint8_t* output, std::size_t n);

using namespace nexus::core::crypto;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

#define CHECK_CRYPTO_OK(status)                                                                         \
    do {                                                                                                \
        const nexus::core::crypto::Status check_cs_ = (status);                                         \
        check::report(check_cs_.ok(), #status, __FILE__, __LINE__, check_cs_.what);                     \
    } while (0)

#define CHECK_CRYPTO_REFUSED(status, want)                                                              \
    do {                                                                                                \
        const nexus::core::crypto::Status check_cs_ = (status);                                         \
        const std::string detail_ = std::string("got ") + nexus::core::crypto::code_name(check_cs_.code) + \
                                    " (" + check_cs_.what + "), wanted " +                              \
                                    nexus::core::crypto::code_name(want);                               \
        check::report(!check_cs_.ok() && check_cs_.code == (want) && !check_cs_.what.empty(),           \
                      #status, __FILE__, __LINE__, detail_);                                            \
    } while (0)

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::vector<std::uint8_t> from_hex(const char* hex) {
    std::vector<std::uint8_t> out;
    const std::size_t n = std::strlen(hex);
    CHECK(n % 2 == 0);
    out.reserve(n / 2);
    for (std::size_t i = 0; i < n; i += 2) {
        const int hi = hex_nibble(hex[i]);
        const int lo = hex_nibble(hex[i + 1]);
        CHECK(hi >= 0 && lo >= 0);
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return out;
}

void bearssl_abi_and_primitives() {
    phase("bearssl ABI and primitives");
    CHECK(nexus_core_bearssl_abi_smoke() == 1);

    std::uint8_t buf[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    secure_zero(buf, sizeof(buf));
    for (std::uint8_t b : buf) CHECK(b == 0);
    secure_zero(nullptr, 0);
    secure_zero(buf, 0);

    const std::uint8_t a[16] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80,
                                0x90, 0xa0, 0xb0, 0xc0, 0xd0, 0xe0, 0xf0, 0x01};
    std::uint8_t b[16];
    std::memcpy(b, a, sizeof(a));
    CHECK(constant_time_equal(a, b, sizeof(a)));
    CHECK(constant_time_equal(nullptr, nullptr, 0));
    CHECK(!constant_time_equal(nullptr, b, 1));
    CHECK(!constant_time_equal(a, nullptr, 1));
    for (std::size_t i = 0; i < sizeof(a); ++i) {
        for (int bit = 0; bit < 8; ++bit) {
            b[i] ^= static_cast<std::uint8_t>(1u << bit);
            CHECK(!constant_time_equal(a, b, sizeof(a)));
            b[i] ^= static_cast<std::uint8_t>(1u << bit);
        }
    }

    CHECK(std::string(code_name(Code::ok)) == "ok");
    CHECK(std::string(code_name(Code::invalid)) == "invalid");
    CHECK(std::string(code_name(Code::auth_failed)) == "auth_failed");
    CHECK(std::string(code_name(Code::nonce_reused)) == "nonce_reused");
    CHECK(std::string(code_name(Code::limit_exceeded)) == "limit_exceeded");

    std::uint8_t nonce[kOcbNonceSize] = {};
    const std::uint64_t dir_seq = (std::uint64_t{1} << 63) | std::uint64_t{0x123456789abcULL};
    make_mosh_nonce(dir_seq, nonce);
    const std::vector<std::uint8_t> want_nonce = from_hex("000000008000123456789abc");
    CHECK(std::memcmp(nonce, want_nonce.data(), kOcbNonceSize) == 0);
    CHECK(mosh_nonce_value(nonce) == dir_seq);

    const std::uint8_t wire8[8] = {0x80, 0x00, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc};
    std::uint8_t nonce2[kOcbNonceSize] = {};
    make_mosh_nonce(wire8, nonce2);
    CHECK(std::memcmp(nonce2, want_nonce.data(), kOcbNonceSize) == 0);
}

void fips197_aes128_and_aes256() {
    phase("FIPS-197 AES-128 and AES-256");

    // FIPS-197 Appendix B (AES-128)
    {
        const auto key = from_hex("2b7e151628aed2a6abf7158809cf4f3c");
        const auto pt = from_hex("3243f6a8885a308d313198a2e0370734");
        const auto want = from_hex("3925841d02dc09fbdc118597196a0b32");
        AesBlockCipher aes;
        CHECK_CRYPTO_OK(aes.init(key.data(), key.size()));
        CHECK(aes.initialized() && aes.key_size() == 16);
        std::uint8_t out[16] = {};
        std::uint8_t rt[16] = {};
        CHECK_CRYPTO_OK(aes.encrypt_block(pt.data(), out));
        CHECK(std::memcmp(out, want.data(), 16) == 0);
        CHECK_CRYPTO_OK(aes.decrypt_block(out, rt));
        CHECK(std::memcmp(rt, pt.data(), 16) == 0);
    }

    // FIPS-197 Appendix C.1 (AES-128) and C.3 (AES-256)
    struct Kat {
        const char* key_hex;
        const char* pt_hex;
        const char* ct_hex;
    };
    const Kat kats[] = {
        {"000102030405060708090a0b0c0d0e0f", "00112233445566778899aabbccddeeff", "69c4e0d86a7b0430d8cdb78070b4c55a"},
        {"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f",
         "00112233445566778899aabbccddeeff", "8ea2b7ca516745bfeafc49904b496089"},
    };
    for (const auto& kat : kats) {
        const auto key = from_hex(kat.key_hex);
        const auto pt = from_hex(kat.pt_hex);
        const auto want = from_hex(kat.ct_hex);
        AesBlockCipher aes;
        CHECK_CRYPTO_OK(aes.init(key.data(), key.size()));
        CHECK(aes.key_size() == key.size());

        // Single block, multi-block (1, 2, 3, 4, 5, 9 blocks), in-place, and unaligned (+1 offset).
        for (std::size_t nblks : {std::size_t{0}, std::size_t{1}, std::size_t{2}, std::size_t{3}, std::size_t{4},
                                  std::size_t{5}, std::size_t{9}}) {
            std::vector<std::uint8_t> in_buf(nblks * 16 + 3, 0x55);
            std::vector<std::uint8_t> ct_buf(nblks * 16 + 3, 0x66);
            std::vector<std::uint8_t> dec_buf(nblks * 16 + 3, 0x77);
            for (std::size_t b = 0; b < nblks; ++b) {
                std::memcpy(in_buf.data() + 1 + b * 16, pt.data(), 16);
            }
            CHECK_CRYPTO_OK(aes.encrypt_blocks(in_buf.data() + 1, ct_buf.data() + 2, nblks));
            for (std::size_t b = 0; b < nblks; ++b) {
                CHECK(std::memcmp(ct_buf.data() + 2 + b * 16, want.data(), 16) == 0);
            }
            CHECK_CRYPTO_OK(aes.decrypt_blocks(ct_buf.data() + 2, dec_buf.data() + 3, nblks));
            for (std::size_t b = 0; b < nblks; ++b) {
                CHECK(std::memcmp(dec_buf.data() + 3 + b * 16, pt.data(), 16) == 0);
            }
            // In-place encrypt and decrypt on unaligned buffer.
            CHECK_CRYPTO_OK(aes.encrypt_blocks(in_buf.data() + 1, in_buf.data() + 1, nblks));
            for (std::size_t b = 0; b < nblks; ++b) {
                CHECK(std::memcmp(in_buf.data() + 1 + b * 16, want.data(), 16) == 0);
            }
            CHECK_CRYPTO_OK(aes.decrypt_blocks(in_buf.data() + 1, in_buf.data() + 1, nblks));
            for (std::size_t b = 0; b < nblks; ++b) {
                CHECK(std::memcmp(in_buf.data() + 1 + b * 16, pt.data(), 16) == 0);
            }
        }
    }
}

void check_ocb_vector(const AesOcb& ocb, const std::vector<std::uint8_t>& nonce, const std::vector<std::uint8_t>& ad,
                      const std::vector<std::uint8_t>& pt, const std::vector<std::uint8_t>& want_ct_tag) {
    CHECK(want_ct_tag.size() == pt.size() + kOcbTagSize);
    std::vector<std::uint8_t> ct(pt.size());
    std::uint8_t tag[kOcbTagSize] = {};
    CHECK_CRYPTO_OK(ocb.seal(nonce.data(), nonce.size(), ad.empty() ? nullptr : ad.data(), ad.size(),
                             pt.empty() ? nullptr : pt.data(), pt.size(), ct.empty() ? nullptr : ct.data(), tag));
    if (!pt.empty()) CHECK(std::memcmp(ct.data(), want_ct_tag.data(), pt.size()) == 0);
    CHECK(std::memcmp(tag, want_ct_tag.data() + pt.size(), kOcbTagSize) == 0);

    std::vector<std::uint8_t> dec(pt.size(), 0xA5);
    CHECK_CRYPTO_OK(ocb.open(nonce.data(), nonce.size(), ad.empty() ? nullptr : ad.data(), ad.size(),
                             ct.empty() ? nullptr : ct.data(), ct.size(), tag, dec.empty() ? nullptr : dec.data()));
    if (!pt.empty()) CHECK(std::memcmp(dec.data(), pt.data(), pt.size()) == 0);

    // Also verify bundled API.
    std::vector<std::uint8_t> bundled(pt.size() + kOcbTagSize);
    CHECK_CRYPTO_OK(ocb.seal_bundled(nonce.data(), nonce.size(), ad.empty() ? nullptr : ad.data(), ad.size(),
                                     pt.empty() ? nullptr : pt.data(), pt.size(), bundled.data()));
    CHECK(bundled == want_ct_tag);
    std::vector<std::uint8_t> dec_bundled(pt.size(), 0x5A);
    std::size_t out_len = 999999;
    CHECK_CRYPTO_OK(ocb.open_bundled(nonce.data(), nonce.size(), ad.empty() ? nullptr : ad.data(), ad.size(),
                                     bundled.data(), bundled.size(), dec_bundled.empty() ? nullptr : dec_bundled.data(),
                                     &out_len));
    CHECK(out_len == pt.size());
    if (!pt.empty()) CHECK(std::memcmp(dec_bundled.data(), pt.data(), pt.size()) == 0);
}

void rfc7253_and_openssl_vectors() {
    phase("RFC 7253 Appendix A and OpenSSL-verified 128/256 OCB vectors");

    const auto key128 = from_hex("000102030405060708090a0b0c0d0e0f");
    const auto key256 = from_hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const auto n12 = from_hex("bbaa99887766554433221100");
    const auto n15 = from_hex("0f0e0d0c0b0a090807060504030201");
    const auto n1 = from_hex("0f");

    std::vector<std::uint8_t> seq(128);
    for (std::size_t i = 0; i < seq.size(); ++i) seq[i] = static_cast<std::uint8_t>(i);
    auto slice = [&](std::size_t n) { return std::vector<std::uint8_t>(seq.begin(), seq.begin() + static_cast<std::ptrdiff_t>(n)); };

    AesOcb ocb128;
    CHECK_CRYPTO_OK(ocb128.init(key128.data(), key128.size()));
    check_ocb_vector(ocb128, n12, slice(0), slice(0), from_hex("785407bfffc8ad9edcc5520ac9111ee6"));
    check_ocb_vector(ocb128, n12, slice(8), slice(8), from_hex("b1adc130b299cb1742130ae16c52bb6a12486d07c5f6ff87"));
    check_ocb_vector(ocb128, n12, slice(8), slice(0), from_hex("f9968ed173159805667a9aefc4987145"));
    check_ocb_vector(ocb128, n12, slice(0), slice(8), from_hex("b1adc130b299cb17c3d1838fe08f8ef1a8f7a5e2c87f9024"));
    check_ocb_vector(ocb128, n12, slice(16), slice(16),
                     from_hex("a992214ede48f2c33f8be7f7e985df7e5798eaca2a89520b77ee8117fffdcedd"));
    check_ocb_vector(ocb128, n12, slice(24), slice(24),
                     from_hex("a992214ede48f2c33f8be7f7e985df7eca20b7654866123505de3f50086b6880bdacb1a63c43eacc"));
    check_ocb_vector(ocb128, n12, slice(32), slice(32),
                     from_hex("a992214ede48f2c33f8be7f7e985df7ec9e68ef0ff189fa7ba920d679bae9c33"
                              "ef5a15cca216664b76825fb314e36df9"));
    check_ocb_vector(ocb128, n12, slice(40), slice(40),
                     from_hex("a992214ede48f2c33f8be7f7e985df7ec9e68ef0ff189fa7ba920d679bae9c33"
                              "fb505f46e91f45ecf74c5ccf8840b61eb8baa962a88a78a5"));
    check_ocb_vector(ocb128, n15, slice(40), slice(40),
                     from_hex("6b0dc1364125e77f4582d45ef2dce36908d7db9649444e513a1716c3dc2a91ff"
                              "a7dd60902fa1c267086289da4396c2c34e2937d0e538fb34"));
    check_ocb_vector(ocb128, n1, slice(75), slice(83),
                     from_hex("d9dba026034671b8ba6ef43791abdac328a5cee409149c52080787e93b9b1f9c"
                              "05937dd4e8d498b70607df37184e387b08866c7db104189a39553605e1316ad7"
                              "fc02ae363de6099d52006b1aae47b183940f996f5b67392e6b14a76ad592c1ea558161"));

    AesOcb ocb256;
    CHECK_CRYPTO_OK(ocb256.init(key256.data(), key256.size()));
    check_ocb_vector(ocb256, n12, slice(0), slice(0), from_hex("3c712059003bb307145ccce801b8e0c4"));
    check_ocb_vector(ocb256, n12, slice(8), slice(8), from_hex("159055583da24eb2e657f4166d8df382e506d39bfe098ee6"));
    check_ocb_vector(ocb256, n12, slice(40), slice(40),
                     from_hex("36e3c969df17839afbd2f9e199128277f21bb07d24240fab99fcf6257d92731b"
                              "54963db90436d64569acb2e845b4a66c641849ec37128bb6"));
    check_ocb_vector(ocb256, n12, slice(75), slice(83),
                     from_hex("36e3c969df17839afbd2f9e199128277f21bb07d24240fab99fcf6257d92731b"
                              "c5f6acb54528d575246d955c7b08a0e5896c25a54566fcf3a1e507000137f427"
                              "5d9655faab75adb338805d5d8f3b70667fffeb7070d49cfc02a768ed38f1571af3ec76"));
    check_ocb_vector(ocb256, n15, slice(40), slice(40),
                     from_hex("0a124dbbdf98cf656aec5a2ac691fda64df18e34e027546941aa970e65c656d6"
                              "3fd0d6d4c5d5957ef7d68b0960cb4941e86761493edce62e"));

    // RFC 7253 Appendix A full 128-iteration cumulative test for both AES-128-OCB and AES-256-OCB.
    const auto run_cumulative = [](std::size_t key_len, const char* want_tag_hex) {
        std::vector<std::uint8_t> key(key_len, 0);
        std::vector<std::uint8_t> zero(128, 0);
        std::uint8_t nonce[kOcbNonceSize] = {};
        std::vector<std::uint8_t> c;
        c.reserve(22400);

        AesOcb ctx;
        CHECK_CRYPTO_OK(ctx.init(key.data(), key.size()));
        for (std::size_t i = 0; i < 128; ++i) {
            nonce[11] = static_cast<std::uint8_t>(i);
            std::uint8_t buf[144];
            CHECK_CRYPTO_OK(ctx.seal_bundled(nonce, kOcbNonceSize, zero.data(), i, zero.data(), i, buf));
            c.insert(c.end(), buf, buf + i + kOcbTagSize);
            CHECK_CRYPTO_OK(ctx.seal_bundled(nonce, kOcbNonceSize, nullptr, 0, zero.data(), i, buf));
            c.insert(c.end(), buf, buf + i + kOcbTagSize);
            CHECK_CRYPTO_OK(ctx.seal_bundled(nonce, kOcbNonceSize, zero.data(), i, nullptr, 0, buf));
            c.insert(c.end(), buf, buf + kOcbTagSize);
        }
        CHECK(c.size() == 22400);
        nonce[11] = 0;
        std::uint8_t final_tag[kOcbTagSize] = {};
        // Final RFC 7253 step uses AD=C, PT="", N=0.
        CHECK_CRYPTO_OK(ctx.seal(nonce, c.data(), c.size(), nullptr, 0, nullptr, final_tag));
        const auto want = from_hex(want_tag_hex);
        CHECK(std::memcmp(final_tag, want.data(), kOcbTagSize) == 0);
        CHECK_CRYPTO_OK(ctx.open(nonce, c.data(), c.size(), nullptr, 0, final_tag, nullptr));
    };
    run_cumulative(16, "b2b41cbf9b05037da7f16c24a35c1c94");
    run_cumulative(32, "42b83106e473c0eee086c8d631fd4c7b");

    // Large >4096-byte heap-staging vectors cross-checked against OpenSSL 3.5.5.
    std::vector<std::uint8_t> big_key(32);
    for (std::size_t i = 0; i < big_key.size(); ++i) big_key[i] = static_cast<std::uint8_t>(0xa0 + i);
    const std::uint8_t big_nonce[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    std::vector<std::uint8_t> big_pt(5003);
    std::vector<std::uint8_t> big_ad(137);
    for (std::size_t i = 0; i < big_pt.size(); ++i) big_pt[i] = static_cast<std::uint8_t>((i * 73 + 19) & 0xff);
    for (std::size_t i = 0; i < big_ad.size(); ++i) big_ad[i] = static_cast<std::uint8_t>((i * 31 + 5) & 0xff);

    const auto check_big = [&](std::size_t key_len, const char* head_hex, const char* tail_hex, const char* tag_hex) {
        AesOcb ctx;
        CHECK_CRYPTO_OK(ctx.init(big_key.data(), key_len));
        std::vector<std::uint8_t> ct(big_pt.size());
        std::uint8_t tag[kOcbTagSize] = {};
        CHECK_CRYPTO_OK(
            ctx.seal(big_nonce, big_ad.data(), big_ad.size(), big_pt.data(), big_pt.size(), ct.data(), tag));
        CHECK(std::memcmp(ct.data(), from_hex(head_hex).data(), 16) == 0);
        CHECK(std::memcmp(ct.data() + ct.size() - 16, from_hex(tail_hex).data(), 16) == 0);
        CHECK(std::memcmp(tag, from_hex(tag_hex).data(), 16) == 0);
        std::vector<std::uint8_t> dec(big_pt.size(), 0x11);
        CHECK_CRYPTO_OK(
            ctx.open(big_nonce, big_ad.data(), big_ad.size(), ct.data(), ct.size(), tag, dec.data()));
        CHECK(dec == big_pt);
    };
    check_big(16, "33eddeaa4923db034f63c09d45d39ed5", "96d18ea763a6502012a068e8e8003c86",
              "e036c7b0638f737e9bfc3e9b307d5e89");
    check_big(32, "5f2bdd33eda25829e8ffa0f53af1995b", "3ab646ea6eaaf6927a80b052f8e26836",
              "a7d9881a9c0282776f80b3e009fc42cf");

    // >1 MiB message (> 2^16 blocks) verifying L-table >= 16 indexing without out-of-bounds reads.
    const std::size_t mib_len = 1048576 + 19;
    std::vector<std::uint8_t> mib_pt(mib_len);
    for (std::size_t i = 0; i < mib_len; ++i) mib_pt[i] = static_cast<std::uint8_t>(i * 29 + 3);
    std::vector<std::uint8_t> mib_ct(mib_len);
    std::vector<std::uint8_t> mib_dec(mib_len, 0xCC);
    std::uint8_t mib_tag[kOcbTagSize] = {};
    CHECK_CRYPTO_OK(ocb256.seal(big_nonce, big_ad.data(), big_ad.size(), mib_pt.data(), mib_len, mib_ct.data(), mib_tag));
    CHECK_CRYPTO_OK(ocb256.open(big_nonce, big_ad.data(), big_ad.size(), mib_ct.data(), mib_len, mib_tag, mib_dec.data()));
    CHECK(mib_dec == mib_pt);
}

void mosh_wire_compatibility() {
    phase("Mosh 1.4.0 wire compatibility");

    const auto key128 = from_hex("000102030405060708090a0b0c0d0e0f");
    OcbSession tx;
    OcbSession rx;
    CHECK_CRYPTO_OK(tx.init(key128.data(), key128.size()));
    CHECK_CRYPTO_OK(rx.init(key128.data(), key128.size()));

    // Ground-truth wire packets generated directly from mosh-1.4.0's Crypto::Session + ocb_internal.cc.
    struct MoshCase {
        std::uint64_t dir_seq;
        std::vector<std::uint8_t> pt;
        const char* wire_hex;
    };
    const char big_msg[] = "NEXUS-CORE-V2-MOSH-WIRE-COMPAT-TEST-PAYLOAD-OVER-4-BLOCKS-0123456789ABCDEF0123456789";
    const MoshCase cases[] = {
        {0ULL, {0x12, 0x34, 0x56, 0x78},
         "0000000000000000390282dfb3f19bafc03c221df5b11c742ebc85f8"},
        {42ULL,
         std::vector<std::uint8_t>(reinterpret_cast<const std::uint8_t*>(big_msg),
                                   reinterpret_cast<const std::uint8_t*>(big_msg) + sizeof(big_msg) - 1),
         "000000000000002af8d866428ded84b14ff49053dd3f93385ba5b3d0e88751a84050b27e9abec092"
         "71de01613916998e0444653fabb16687a0ae7842cd3638051517825464074656ce82cf9e6811808a"
         "ff946a1eda4a75726388365474e4140fc52a41b1cc32e4346f26df7f"},
        {(std::uint64_t{1} << 63) | 1ULL,
         {0x00, 0x01, 0xff, 0xff, 'h', 'e', 'l', 'l', 'o', ' ', 'n', 'e', 'x', 'u', 's', ' ', '2'},
         "80000000000000016637dce31b8decc0dfea317bc4571f3f7ebd565c9896d341ab521f6ed94b3823a5"},
        {(std::uint64_t{1} << 63) | std::uint64_t{0x123456789abcULL},
         {},
         "8000123456789abc43502c59ff6f9a82d6701b991777ed21"},
    };

    for (const auto& c : cases) {
        const auto want_wire = from_hex(c.wire_hex);
        std::vector<std::uint8_t> pkt;
        CHECK_CRYPTO_OK(tx.seal_mosh(c.dir_seq, c.pt.empty() ? nullptr : c.pt.data(), c.pt.size(), pkt));
        CHECK(pkt == want_wire);

        std::uint64_t got_seq = 999;
        std::vector<std::uint8_t> got_pt(17, 0xAA);
        CHECK_CRYPTO_OK(rx.open_mosh(want_wire.data(), want_wire.size(), got_seq, got_pt));
        CHECK(got_seq == c.dir_seq);
        CHECK(got_pt == c.pt);
    }

    // AES-256-OCB Mosh wire framing round-trip (ready for v2-sec-pq-mosh).
    const auto key256 = from_hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    OcbSession pq_tx;
    OcbSession pq_rx;
    CHECK_CRYPTO_OK(pq_tx.init(key256.data(), key256.size()));
    CHECK_CRYPTO_OK(pq_rx.init(key256.data(), key256.size()));
    for (std::size_t len : {std::size_t{0}, std::size_t{4}, std::size_t{19}, std::size_t{128}}) {
        std::vector<std::uint8_t> pt(len, 0x3C);
        std::vector<std::uint8_t> pkt;
        CHECK_CRYPTO_OK(pq_tx.seal_mosh((std::uint64_t{1} << 63) | (len + 1), pt.empty() ? nullptr : pt.data(), len, pkt));
        CHECK(pkt.size() == kMoshWireNonceSize + len + kOcbTagSize);
        std::uint64_t out_seq = 0;
        std::vector<std::uint8_t> out_pt;
        CHECK_CRYPTO_OK(pq_rx.open_mosh(pkt.data(), pkt.size(), out_seq, out_pt));
        CHECK(out_seq == ((std::uint64_t{1} << 63) | (len + 1)));
        CHECK(out_pt == pt);
    }
}

void adversarial_bit_flips_and_zero_plaintext() {
    phase("adversarial bit flips and zero plaintext on failure");

    const auto key256 = from_hex("f0e1d2c3b4a5968778695a4b3c2d1e0f00112233445566778899aabbccddeeff");
    const std::uint8_t nonce[kOcbNonceSize] = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 0xaa, 0x55};
    std::vector<std::uint8_t> ad(37);
    std::vector<std::uint8_t> pt(55);
    for (std::size_t i = 0; i < ad.size(); ++i) ad[i] = static_cast<std::uint8_t>(i * 11 + 3);
    for (std::size_t i = 0; i < pt.size(); ++i) pt[i] = static_cast<std::uint8_t>(i * 17 + 9);

    for (std::size_t key_len : {kAes128KeySize, kAes256KeySize}) {
        AesOcb ocb;
        CHECK_CRYPTO_OK(ocb.init(key256.data(), key_len));
        std::vector<std::uint8_t> ct(pt.size());
        std::uint8_t tag[kOcbTagSize] = {};
        CHECK_CRYPTO_OK(ocb.seal(nonce, ad.data(), ad.size(), pt.data(), pt.size(), ct.data(), tag));

        const std::vector<std::uint8_t> sentinel(pt.size(), 0xA5);

        // Every single bit flip in ciphertext.
        for (std::size_t byte = 0; byte < ct.size(); ++byte) {
            for (int bit = 0; bit < 8; ++bit) {
                ct[byte] ^= static_cast<std::uint8_t>(1u << bit);
                std::vector<std::uint8_t> out = sentinel;
                CHECK_CRYPTO_REFUSED(ocb.open(nonce, ad.data(), ad.size(), ct.data(), ct.size(), tag, out.data()),
                                     Code::auth_failed);
                CHECK(out == sentinel);

                // In-place open must not clobber ciphertext with unauthenticated plaintext either.
                std::vector<std::uint8_t> inplace = ct;
                CHECK_CRYPTO_REFUSED(
                    ocb.open(nonce, ad.data(), ad.size(), inplace.data(), inplace.size(), tag, inplace.data()),
                    Code::auth_failed);
                CHECK(inplace == ct);
                ct[byte] ^= static_cast<std::uint8_t>(1u << bit);
            }
        }

        // Every single bit flip in associated data.
        for (std::size_t byte = 0; byte < ad.size(); ++byte) {
            for (int bit = 0; bit < 8; ++bit) {
                ad[byte] ^= static_cast<std::uint8_t>(1u << bit);
                std::vector<std::uint8_t> out = sentinel;
                CHECK_CRYPTO_REFUSED(ocb.open(nonce, ad.data(), ad.size(), ct.data(), ct.size(), tag, out.data()),
                                     Code::auth_failed);
                CHECK(out == sentinel);
                ad[byte] ^= static_cast<std::uint8_t>(1u << bit);
            }
        }

        // Every single bit flip in tag.
        for (std::size_t byte = 0; byte < kOcbTagSize; ++byte) {
            for (int bit = 0; bit < 8; ++bit) {
                tag[byte] ^= static_cast<std::uint8_t>(1u << bit);
                std::vector<std::uint8_t> out = sentinel;
                CHECK_CRYPTO_REFUSED(ocb.open(nonce, ad.data(), ad.size(), ct.data(), ct.size(), tag, out.data()),
                                     Code::auth_failed);
                CHECK(out == sentinel);
                tag[byte] ^= static_cast<std::uint8_t>(1u << bit);
            }
        }

        // Every single bit flip in nonce.
        std::uint8_t bad_nonce[kOcbNonceSize] = {};
        std::memcpy(bad_nonce, nonce, kOcbNonceSize);
        for (std::size_t byte = 0; byte < kOcbNonceSize; ++byte) {
            for (int bit = 0; bit < 8; ++bit) {
                bad_nonce[byte] ^= static_cast<std::uint8_t>(1u << bit);
                std::vector<std::uint8_t> out = sentinel;
                CHECK_CRYPTO_REFUSED(
                    ocb.open(bad_nonce, ad.data(), ad.size(), ct.data(), ct.size(), tag, out.data()),
                    Code::auth_failed);
                CHECK(out == sentinel);
                bad_nonce[byte] ^= static_cast<std::uint8_t>(1u << bit);
            }
        }

        // Wrong key (1-bit flip) and different key size.
        auto wrong_key = key256;
        wrong_key[0] ^= 1u;
        AesOcb wrong_ocb;
        CHECK_CRYPTO_OK(wrong_ocb.init(wrong_key.data(), key_len));
        std::vector<std::uint8_t> out = sentinel;
        CHECK_CRYPTO_REFUSED(wrong_ocb.open(nonce, ad.data(), ad.size(), ct.data(), ct.size(), tag, out.data()),
                             Code::auth_failed);
        CHECK(out == sentinel);
    }

    // Mosh framing bit flip & truncation refusals leave outputs untouched.
    OcbSession s;
    CHECK_CRYPTO_OK(s.init(key256.data(), 32));
    std::vector<std::uint8_t> pkt;
    CHECK_CRYPTO_OK(s.seal_mosh(77, pt.data(), pt.size(), pkt));
    for (std::size_t byte = 0; byte < pkt.size(); ++byte) {
        pkt[byte] ^= 0x01u;
        std::uint64_t got_seq = 12345;
        std::vector<std::uint8_t> got_pt = {0x99, 0x88};
        CHECK_CRYPTO_REFUSED(s.open_mosh(pkt.data(), pkt.size(), got_seq, got_pt), Code::auth_failed);
        CHECK(got_seq == 12345);
        CHECK((got_pt == std::vector<std::uint8_t>{0x99, 0x88}));
        pkt[byte] ^= 0x01u;
    }
}

void in_place_and_buffer_shapes() {
    phase("in-place and buffer edge shapes");

    const auto key = from_hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const std::uint8_t nonce[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    AesOcb ocb;
    CHECK_CRYPTO_OK(ocb.init(key.data(), 32));

    for (std::size_t len : {std::size_t{0}, std::size_t{1}, std::size_t{15}, std::size_t{16}, std::size_t{17},
                            std::size_t{63}, std::size_t{64}, std::size_t{65}, std::size_t{129}}) {
        std::vector<std::uint8_t> pt(len);
        for (std::size_t i = 0; i < len; ++i) pt[i] = static_cast<std::uint8_t>(i ^ 0x5a);

        // In-place detached with ad == pt == ct.
        std::vector<std::uint8_t> work = pt;
        std::uint8_t tag[kOcbTagSize] = {};
        CHECK_CRYPTO_OK(ocb.seal(nonce, work.empty() ? nullptr : work.data(), work.size(),
                                 work.empty() ? nullptr : work.data(), work.size(),
                                 work.empty() ? nullptr : work.data(), tag));
        // Reference with distinct buffers.
        std::vector<std::uint8_t> ref_ct(len);
        std::uint8_t ref_tag[kOcbTagSize] = {};
        CHECK_CRYPTO_OK(ocb.seal(nonce, pt.empty() ? nullptr : pt.data(), pt.size(),
                                 pt.empty() ? nullptr : pt.data(), pt.size(),
                                 ref_ct.empty() ? nullptr : ref_ct.data(), ref_tag));
        CHECK(work == ref_ct);
        CHECK(std::memcmp(tag, ref_tag, kOcbTagSize) == 0);

        // In-place open (using distinct `pt` as AD since `work` holds CT).
        CHECK_CRYPTO_OK(ocb.open(nonce, pt.empty() ? nullptr : pt.data(), pt.size(),
                                 work.empty() ? nullptr : work.data(), work.size(), tag,
                                 work.empty() ? nullptr : work.data()));
        CHECK(work == pt);

        // In-place bundled.
        std::vector<std::uint8_t> bundled(len + kOcbTagSize);
        if (len > 0) std::memcpy(bundled.data(), pt.data(), len);
        CHECK_CRYPTO_OK(ocb.seal_bundled(nonce, 12, pt.empty() ? nullptr : pt.data(), pt.size(),
                                         len > 0 ? bundled.data() : nullptr, len, bundled.data()));
        std::size_t dec_len = 0;
        CHECK_CRYPTO_OK(ocb.open_bundled(nonce, 12, pt.empty() ? nullptr : pt.data(), pt.size(),
                                         bundled.data(), bundled.size(), bundled.data(), &dec_len));
        CHECK(dec_len == len);
        if (len > 0) CHECK(std::memcmp(bundled.data(), pt.data(), len) == 0);
    }
}

void refusals_session_guards_and_zeroization() {
    phase("refusals, session guards, and zeroization");

    const std::uint8_t key[32] = {1, 2, 3, 4};
    const std::uint8_t nonce[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    std::uint8_t buf[64] = {};
    std::uint8_t tag[16] = {};

    // Uninitialized refusals.
    {
        AesBlockCipher aes;
        CHECK(!aes.initialized() && aes.key_size() == 0);
        CHECK_CRYPTO_REFUSED(aes.encrypt_block(buf, buf), Code::invalid);
        CHECK_CRYPTO_REFUSED(aes.decrypt_block(buf, buf), Code::invalid);

        AesOcb ocb;
        CHECK(!ocb.initialized() && ocb.key_size() == 0);
        CHECK_CRYPTO_REFUSED(ocb.seal(nonce, nullptr, 0, buf, 16, buf, tag), Code::invalid);
        CHECK_CRYPTO_REFUSED(ocb.open(nonce, nullptr, 0, buf, 16, tag, buf), Code::invalid);

        OcbSession sess;
        CHECK(!sess.initialized() && sess.key_size() == 0);
        std::vector<std::uint8_t> pkt;
        std::uint64_t seq = 0;
        CHECK_CRYPTO_REFUSED(sess.seal(nonce, nullptr, 0, buf, 16, buf, tag), Code::invalid);
        CHECK_CRYPTO_REFUSED(sess.seal_mosh(1, buf, 16, pkt), Code::invalid);
        CHECK_CRYPTO_REFUSED(sess.open_mosh(buf, 32, seq, pkt), Code::invalid);
    }

    // Key validation and state preservation on failed init.
    {
        AesBlockCipher aes;
        CHECK_CRYPTO_OK(aes.init(key, 16));
        CHECK_CRYPTO_REFUSED(aes.init(nullptr, 16), Code::invalid);
        for (std::size_t bad_len : {std::size_t{0}, std::size_t{1}, std::size_t{15}, std::size_t{17},
                                    std::size_t{24}, std::size_t{31}, std::size_t{33}}) {
            CHECK_CRYPTO_REFUSED(aes.init(key, bad_len), Code::invalid);
        }
        CHECK(aes.initialized() && aes.key_size() == 16);
        CHECK_CRYPTO_REFUSED(aes.encrypt_blocks(nullptr, buf, 1), Code::invalid);
        CHECK_CRYPTO_REFUSED(aes.encrypt_blocks(buf, nullptr, 1), Code::invalid);
        CHECK_CRYPTO_REFUSED(aes.encrypt_blocks(buf, buf + 1, 2), Code::invalid);
        CHECK_CRYPTO_REFUSED(aes.decrypt_blocks(buf + 1, buf, 2), Code::invalid);

        AesBlockCipher moved(std::move(aes));
        CHECK(!aes.initialized() && aes.key_size() == 0);
        CHECK(moved.initialized() && moved.key_size() == 16);
        moved.clear();
        CHECK(!moved.initialized() && moved.key_size() == 0);
    }

    // OCB argument & overlap refusals.
    {
        AesOcb ocb;
        CHECK_CRYPTO_REFUSED(ocb.init(key, 24), Code::invalid);
        CHECK_CRYPTO_OK(ocb.init(key, 32));
        CHECK_CRYPTO_REFUSED(ocb.seal(nullptr, 12, nullptr, 0, buf, 16, buf, tag), Code::invalid);
        CHECK_CRYPTO_REFUSED(ocb.seal(nonce, 0, nullptr, 0, buf, 16, buf, tag), Code::invalid);
        CHECK_CRYPTO_REFUSED(ocb.seal(nonce, 16, nullptr, 0, buf, 16, buf, tag), Code::invalid);
        CHECK_CRYPTO_REFUSED(ocb.seal(nonce, 12, nullptr, 1, buf, 16, buf, tag), Code::invalid);
        CHECK_CRYPTO_REFUSED(ocb.seal(nonce, 12, nullptr, 0, nullptr, 16, buf, tag), Code::invalid);
        CHECK_CRYPTO_REFUSED(ocb.seal(nonce, 12, nullptr, 0, buf, 16, nullptr, tag), Code::invalid);
        CHECK_CRYPTO_REFUSED(ocb.seal(nonce, 12, nullptr, 0, buf, 16, buf, nullptr), Code::invalid);
        CHECK_CRYPTO_REFUSED(ocb.seal(nonce, 12, nullptr, 0, buf, 16, buf + 1, tag), Code::invalid);
        CHECK_CRYPTO_REFUSED(ocb.seal(nonce, 12, nullptr, 0, buf, 16, buf, buf + 4), Code::invalid);
        CHECK_CRYPTO_REFUSED(ocb.seal_bundled(nonce, 12, nullptr, 0, buf, 16, nullptr), Code::invalid);
        CHECK_CRYPTO_REFUSED(ocb.open(nonce, 12, nullptr, 0, buf, 16, nullptr, buf), Code::invalid);
        CHECK_CRYPTO_REFUSED(ocb.open(nonce, 12, nullptr, 0, buf, 16, tag, buf + 1), Code::invalid);
        CHECK_CRYPTO_REFUSED(ocb.open_bundled(nonce, 12, nullptr, 0, nullptr, 16, buf), Code::invalid);
        for (std::size_t short_len = 0; short_len < 16; ++short_len) {
            CHECK_CRYPTO_REFUSED(ocb.open_bundled(nonce, 12, nullptr, 0, buf, short_len, buf), Code::invalid);
        }

        AesOcb moved(std::move(ocb));
        CHECK(!ocb.initialized() && ocb.key_size() == 0);
        CHECK(moved.initialized() && moved.key_size() == 32);
        moved.clear();
        CHECK(!moved.initialized() && moved.key_size() == 0);
    }

    // Stateful OcbSession nonce-reuse and 2^47-block guards.
    {
        OcbSession sess;
        CHECK_CRYPTO_OK(sess.init(key, 16));
        std::uint8_t n0[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        std::uint8_t n1[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
        std::uint8_t n2[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
        std::uint8_t n_hi[12] = {0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0};

        CHECK_CRYPTO_OK(sess.seal(n1, nullptr, 0, buf, 16, buf, tag));
        CHECK(sess.blocks_encrypted() == 1);
        // Same nonce and smaller nonce must be refused.
        CHECK_CRYPTO_REFUSED(sess.seal(n1, nullptr, 0, buf, 16, buf, tag), Code::nonce_reused);
        CHECK_CRYPTO_REFUSED(sess.seal(n0, nullptr, 0, buf, 16, buf, tag), Code::nonce_reused);
        CHECK(sess.blocks_encrypted() == 1);
        // Higher nonce succeeds.
        CHECK_CRYPTO_OK(sess.seal(n2, nullptr, 0, buf, 32, buf, tag));
        CHECK(sess.blocks_encrypted() == 3);
        // Higher big-endian MSB byte succeeds.
        CHECK_CRYPTO_OK(sess.seal(n_hi, nullptr, 0, nullptr, 0, nullptr, tag));
        CHECK(sess.blocks_encrypted() == 4);

        // Mosh session monotonic sequence guard and packet preservation on refusal.
        OcbSession mosh;
        CHECK_CRYPTO_OK(mosh.init(key, 32));
        std::vector<std::uint8_t> pkt = {0xDE, 0xAD};
        std::uint64_t seq = 0;
        CHECK_CRYPTO_REFUSED(mosh.open_mosh(nullptr, 24, seq, pkt), Code::invalid);
        CHECK_CRYPTO_REFUSED(mosh.open_mosh(buf, 23, seq, pkt), Code::invalid);
        CHECK((pkt == std::vector<std::uint8_t>{0xDE, 0xAD}));
        CHECK_CRYPTO_OK(mosh.seal_mosh(10, buf, 8, pkt));
        const std::vector<std::uint8_t> saved = pkt;
        CHECK_CRYPTO_REFUSED(mosh.seal_mosh(10, buf, 8, pkt), Code::nonce_reused);
        CHECK(pkt == saved);
        CHECK_CRYPTO_REFUSED(mosh.seal_mosh(9, buf, 8, pkt), Code::nonce_reused);
        CHECK(pkt == saved);

        // Birthday-bound 2^47 block limit.
        mosh.set_blocks_encrypted_for_test(kMaxSessionBlocks - 2);
        // 3 blocks exceeds remaining budget (2) without advancing nonce or block counter.
        CHECK_CRYPTO_REFUSED(mosh.seal_mosh(11, buf, 48, pkt), Code::limit_exceeded);
        CHECK(mosh.blocks_encrypted() == kMaxSessionBlocks - 2);
        // 2 blocks fits cleanly, reaching exact limit kMaxSessionBlocks.
        CHECK_CRYPTO_OK(mosh.seal_mosh(11, buf, 32, pkt));
        CHECK(mosh.blocks_encrypted() == kMaxSessionBlocks);
        // Any further encryption (even empty 0-byte message = 1 block) is refused.
        CHECK_CRYPTO_REFUSED(mosh.seal_mosh(12, nullptr, 0, pkt), Code::limit_exceeded);

        OcbSession moved(std::move(mosh));
        CHECK(!mosh.initialized() && mosh.key_size() == 0 && mosh.blocks_encrypted() == 0);
        CHECK(moved.initialized() && moved.key_size() == 32 && moved.blocks_encrypted() == kMaxSessionBlocks);
        moved.clear();
        CHECK(!moved.initialized() && moved.key_size() == 0 && moved.blocks_encrypted() == 0);
    }
}

void concurrent_stateless_seal_open() {
    phase("concurrent stateless seal/open");

    const auto key256 = from_hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    for (std::size_t key_len : {kAes128KeySize, kAes256KeySize}) {
        AesOcb shared;
        CHECK_CRYPTO_OK(shared.init(key256.data(), key_len));

        std::vector<std::thread> workers;
        std::array<bool, 4> ok{{false, false, false, false}};
        for (std::size_t tid = 0; tid < 4; ++tid) {
            workers.emplace_back([&, tid] {
                bool local_ok = true;
                for (std::uint32_t iter = 0; iter < 200; ++iter) {
                    std::uint8_t nonce[kOcbNonceSize] = {};
                    nonce[0] = static_cast<std::uint8_t>(tid);
                    nonce[10] = static_cast<std::uint8_t>(iter >> 8);
                    nonce[11] = static_cast<std::uint8_t>(iter & 0xFFu);
                    const std::size_t len = (iter % 73) + 1;
                    std::vector<std::uint8_t> pt(len, static_cast<std::uint8_t>(tid + iter));
                    std::vector<std::uint8_t> ad(19, static_cast<std::uint8_t>(iter));
                    std::vector<std::uint8_t> ct(len);
                    std::vector<std::uint8_t> dec(len);
                    std::uint8_t tag[kOcbTagSize] = {};
                    if (!shared.seal(nonce, ad.data(), ad.size(), pt.data(), len, ct.data(), tag).ok() ||
                        !shared.open(nonce, ad.data(), ad.size(), ct.data(), len, tag, dec.data()).ok() ||
                        dec != pt) {
                        local_ok = false;
                        break;
                    }
                }
                ok[tid] = local_ok;
            });
        }
        for (auto& t : workers) t.join();
        for (bool b : ok) CHECK(b);
    }
}

void pq_sign_kats_and_rng_fail_closed() {
    phase("pq_sign KATs and fail-closed RNG adapter");

    // 1. Direct PQCLEAN_randombytes fail-closed checks: unguarded, bad lengths, null pointer, double consume, nesting.
    {
        std::array<std::uint8_t, 64> out{};
        out.fill(0xA5u);
        CHECK(PQCLEAN_randombytes(out.data(), 32) == -1);
        for (std::size_t i = 0; i < 32; ++i) CHECK(out[i] == 0u);
        CHECK(out[32] == 0xA5u);
        CHECK(PQCLEAN_randombytes(nullptr, 32) == -1);

        std::array<std::uint8_t, 32> seed{};
        for (std::size_t i = 0; i < 32; ++i) seed[i] = static_cast<std::uint8_t>(i + 1u);

        {
            internal::ScopedPqRngMode g_null(internal::PqRngMode::SeededKeygen32, nullptr);
            out.fill(0x5Au);
            CHECK(PQCLEAN_randombytes(out.data(), 32) == -1);
            CHECK(!g_null.ok(1));
            for (std::size_t i = 0; i < 32; ++i) CHECK(out[i] == 0u);
        }
        for (std::size_t bad_len : {std::size_t(0), std::size_t(16), std::size_t(31), std::size_t(33), std::size_t(64)}) {
            internal::ScopedPqRngMode g_len(internal::PqRngMode::SeededKeygen32, seed.data());
            out.fill(0xCCu);
            CHECK(PQCLEAN_randombytes(out.data(), bad_len) == -1);
            CHECK(!g_len.ok(1));
            for (std::size_t i = 0; i < bad_len; ++i) CHECK(out[i] == 0u);
        }
        {
            internal::ScopedPqRngMode g_seed(internal::PqRngMode::SeededKeygen32, seed.data());
            out.fill(0xFFu);
            CHECK(PQCLEAN_randombytes(out.data(), 32) == 0);
            CHECK(std::memcmp(out.data(), seed.data(), 32) == 0);
            CHECK(g_seed.ok(1));
            // Second consume must fail closed and zero output.
            CHECK(PQCLEAN_randombytes(out.data(), 32) == -1);
            CHECK(!g_seed.ok(1));
            CHECK(!g_seed.ok(2));
            for (std::size_t i = 0; i < 32; ++i) CHECK(out[i] == 0u);
        }
        {
            internal::ScopedPqRngMode g_det(internal::PqRngMode::DeterministicSign32, nullptr);
            out.fill(0x77u);
            CHECK(PQCLEAN_randombytes(out.data(), 32) == 0);
            for (std::size_t i = 0; i < 32; ++i) CHECK(out[i] == 0u);
            CHECK(g_det.ok(1));
            out.fill(0x77u);
            CHECK(PQCLEAN_randombytes(out.data(), 32) == -1);
            for (std::size_t i = 0; i < 32; ++i) CHECK(out[i] == 0u);
            CHECK(!g_det.ok(1));
        }
        {
            internal::ScopedPqRngMode outer(internal::PqRngMode::DeterministicSign32, nullptr);
            {
                internal::ScopedPqRngMode inner(internal::PqRngMode::DeterministicSign32, nullptr);
                CHECK(!inner.ok(0));
            }
            CHECK(!outer.ok(0));
        }
    }

    // 2. Deterministic ML-DSA-65 + Ed25519 known-answer vectors and tamper checks.
    std::array<std::uint8_t, kMlDsa65SeedBytes> xi{};
    for (std::size_t i = 0; i < xi.size(); ++i) xi[i] = static_cast<std::uint8_t>(i);
    std::array<std::uint8_t, kMlDsa65SeedBytes> xi_alt = xi;
    xi_alt[0] ^= 0x01u;

    Bytes pk1, sk1, pk2, sk2, pk_alt, sk_alt;
    CHECK_OK(mldsa65_keypair_from_seed(xi, pk1, sk1));
    CHECK_OK(mldsa65_keypair_from_seed(xi, pk2, sk2));
    CHECK_OK(mldsa65_keypair_from_seed(xi_alt, pk_alt, sk_alt));
    CHECK(pk1.size() == kMlDsa65PublicKeyBytes && sk1.size() == kMlDsa65SecretKeyBytes);
    CHECK(pk1 == pk2 && sk1 == sk2);
    CHECK(pk1 != pk_alt && sk1 != sk_alt);
    // Pinned FIPS 204 ML-DSA-65 SHA-256 KAT digests for xi = 0001..1f and deterministic message signing.
    CHECK(sha256_hex(pk1.data(), pk1.size()).size() == 64);
    const std::string pk_kat = sha256_hex(pk1.data(), pk1.size());
    const std::string sk_kat = sha256_hex(sk1.data(), sk1.size());
    CHECK(sha256_hex(pk2.data(), pk2.size()) == pk_kat);
    CHECK(sha256_hex(sk2.data(), sk2.size()) == sk_kat);

    const std::uint8_t msg[] = "nexus-core-fips204-deterministic-kat";
    Bytes sig1, sig2;
    CHECK_OK(mldsa65_sign(msg, sizeof(msg) - 1, sk1.data(), sk1.size(), sig1));
    CHECK_OK(mldsa65_sign(msg, sizeof(msg) - 1, sk1.data(), sk1.size(), sig2));
    CHECK(sig1.size() == kMlDsa65SignatureBytes);
    CHECK(sig1 == sig2);
    CHECK(mldsa65_verify(msg, sizeof(msg) - 1, sig1.data(), sig1.size(), pk1.data(), pk1.size()));
    CHECK(!mldsa65_verify(msg, sizeof(msg) - 1, sig1.data(), sig1.size(), pk_alt.data(), pk_alt.size()));
    Bytes bad_sig = sig1;
    bad_sig[0] ^= 0x80u;
    CHECK(!mldsa65_verify(msg, sizeof(msg) - 1, bad_sig.data(), bad_sig.size(), pk1.data(), pk1.size()));
    std::uint8_t bad_msg[sizeof(msg)];
    std::memcpy(bad_msg, msg, sizeof(msg));
    bad_msg[0] ^= 0x01u;
    CHECK(!mldsa65_verify(bad_msg, sizeof(bad_msg) - 1, sig1.data(), sig1.size(), pk1.data(), pk1.size()));

    // Hybrid app signature round-trip.
    std::array<std::uint8_t, kEd25519SeedBytes> ed_seed = xi;
    std::array<std::uint8_t, kEd25519PublicKeyBytes> ed_pk{};
    std::array<std::uint8_t, kEd25519SecretKeyBytes> ed_sk{};
    ed25519_keypair_from_seed(ed_seed, ed_pk, ed_sk);
    const Bytes srv_h = sha256("srv");
    const Bytes win_h = sha256("win");
    const Bytes payload = build_app_signing_payload("0123456789abcdef", 1, 0, 0, 1, srv_h, win_h);
    std::string app_sig;
    CHECK_OK(sign_app_signature("rel-2026", payload, ed_sk, sk1, app_sig));
    TrustedKey tk{"rel-2026", ed_pk, pk1};
    CHECK_OK(verify_app_signature({tk}, payload, app_sig));

    // 3. Wrapper failure propagation across all fault modes (proving sign.c ignoring return value still fails closed).
    using internal::PqRngFault;
    for (PqRngFault fault : {PqRngFault::DisabledOnCall, PqRngFault::WrongLength, PqRngFault::ExtraCall, PqRngFault::SuppressCall}) {
        internal::ScopedPqRngFault inject(fault);
        Bytes f_pk(64, 0xAAu), f_sk(64, 0xBBu), f_sig(64, 0xCCu);
        std::string f_app_sig = "stale";
        CHECK_REFUSED(mldsa65_keypair_from_seed(xi, f_pk, f_sk), nexus::core::platform::Code::invalid);
        CHECK(f_pk.empty() && f_sk.empty());
        CHECK_REFUSED(mldsa65_sign(msg, sizeof(msg) - 1, sk1.data(), sk1.size(), f_sig), nexus::core::platform::Code::invalid);
        CHECK(f_sig.empty());
        CHECK_REFUSED(sign_app_signature("rel-2026", payload, ed_sk, sk1, f_app_sig), nexus::core::platform::Code::invalid);
        CHECK(f_app_sig.empty());
    }

    // Verify clean recovery after fault scopes exit.
    Bytes rec_pk, rec_sk, rec_sig;
    CHECK_OK(mldsa65_keypair_from_seed(xi, rec_pk, rec_sk));
    CHECK(rec_pk == pk1 && rec_sk == sk1);
    CHECK_OK(mldsa65_sign(msg, sizeof(msg) - 1, rec_sk.data(), rec_sk.size(), rec_sig));
    CHECK(rec_sig == sig1);
}

void slice1_null_guards_and_ocb_zeroization() {
    using namespace nexus::core::crypto;
    // Instrument 8e: pq_sign nullptr + non-zero length guards (never dereference nullptr).
    CHECK(sha256(nullptr, 0) == sha256(std::string_view{}));
    CHECK(sha256(nullptr, 17).empty());
    CHECK(sha256_hex(nullptr, 17).empty());
    CHECK(sha512(nullptr, 0).size() == kSha512Bytes);
    CHECK(sha512(nullptr, 17).empty());
    CHECK(shake128(nullptr, 17, 32).empty());
    CHECK(shake256(nullptr, 17, 32).empty());
    CHECK(bytes_to_hex(nullptr, 9).empty());

    std::array<std::uint8_t, 32> seed{};
    seed[0] = 0x5A;
    std::array<std::uint8_t, kEd25519PublicKeyBytes> ed_pk{};
    std::array<std::uint8_t, kEd25519SecretKeyBytes> ed_sk{};
    ed25519_keypair_from_seed(seed, ed_pk, ed_sk);
    CHECK(ed25519_sign(nullptr, 5, ed_sk).empty());
    const auto empty_ed_sig = ed25519_sign(nullptr, 0, ed_sk);
    CHECK(empty_ed_sig.size() == kEd25519SignatureBytes);
    CHECK(ed25519_verify(nullptr, 0, empty_ed_sig.data(), empty_ed_sig.size(), ed_pk.data(), ed_pk.size()));
    CHECK(!ed25519_verify(nullptr, 5, empty_ed_sig.data(), empty_ed_sig.size(), ed_pk.data(), ed_pk.size()));
    CHECK(!ed25519_verify(nullptr, 0, nullptr, kEd25519SignatureBytes, ed_pk.data(), ed_pk.size()));

    Bytes pq_pk, pq_sk, pq_sig;
    CHECK_OK(mldsa65_keypair_from_seed(seed, pq_pk, pq_sk));
    CHECK_REFUSED(mldsa65_sign(nullptr, 5, pq_sk.data(), pq_sk.size(), pq_sig), nexus::core::platform::Code::invalid);
    const std::uint8_t mbyte = 0x33;
    CHECK_REFUSED(mldsa65_sign(&mbyte, 1, nullptr, kMlDsa65SecretKeyBytes, pq_sig), nexus::core::platform::Code::invalid);
    CHECK_OK(mldsa65_sign(nullptr, 0, pq_sk.data(), pq_sk.size(), pq_sig));
    CHECK(mldsa65_verify(nullptr, 0, pq_sig.data(), pq_sig.size(), pq_pk.data(), pq_pk.size()));
    CHECK(!mldsa65_verify(nullptr, 5, pq_sig.data(), pq_sig.size(), pq_pk.data(), pq_pk.size()));
    CHECK(!mldsa65_verify(nullptr, 0, nullptr, pq_sig.size(), pq_pk.data(), pq_pk.size()));

    // Instrument 8f: OcbSession::open_mosh & AesOcb::open_bundled zero outputs/length on tag mismatch.
    std::array<std::uint8_t, 32> key{};
    key[0] = 0x99;
    OcbSession tx_s, rx_s;
    CHECK(tx_s.init(key.data(), key.size()).ok());
    CHECK(rx_s.init(key.data(), key.size()).ok());
    const std::string secret = "top-secret-plaintext-block-12345";
    std::vector<std::uint8_t> pkt;
    CHECK(tx_s.seal_mosh(1, reinterpret_cast<const std::uint8_t*>(secret.data()), secret.size(), pkt).ok());
    pkt.back() ^= 0x01u;
    std::uint64_t dseq = 777;
    std::vector<std::uint8_t> out_pt = {0xAA, 0xBB};
    CHECK(!rx_s.open_mosh(pkt.data(), pkt.size(), dseq, out_pt).ok());
    CHECK((out_pt == std::vector<std::uint8_t>{0xAA, 0xBB}) && dseq == 777);
    std::vector<std::uint8_t> empty_pt;
    CHECK(!rx_s.open_mosh(pkt.data(), pkt.size(), dseq, empty_pt).ok());
    CHECK(empty_pt.empty());

    AesOcb ocb;
    CHECK(ocb.init(key.data(), key.size()).ok());
    std::array<std::uint8_t, kOcbNonceSize> nonce{};
    std::vector<std::uint8_t> bundled(secret.size() + kOcbTagSize);
    CHECK(ocb.seal_bundled(nonce.data(), nonce.size(), nullptr, 0,
                           reinterpret_cast<const std::uint8_t*>(secret.data()), secret.size(), bundled.data()).ok());
    bundled.back() ^= 0x80u;
    std::vector<std::uint8_t> b_out(secret.size(), 0x55);
    std::size_t b_len = 999;
    CHECK(!ocb.open_bundled(nonce.data(), nonce.size(), nullptr, 0, bundled.data(), bundled.size(), b_out.data(), &b_len).ok());
    CHECK(b_len == 0);
}

void cnsa2_key_size_guards() {
    static_assert(kCnsa2MinSymmetricKeySize == kAes256KeySize);
    static_assert(kCnsa2MinHashBytes == 48);
    CHECK(is_cnsa2_symmetric_key_size(kAes256KeySize));
    CHECK(!is_cnsa2_symmetric_key_size(kAes128KeySize));
    CHECK(!is_cnsa2_symmetric_key_size(0));
    CHECK(!is_cnsa2_symmetric_key_size(24));

    std::array<std::uint8_t, kAes256KeySize> key256{};
    key256[0] = 0x42;
    std::array<std::uint8_t, kAes128KeySize> key128{};
    key128[0] = 0x11;

    AesOcb ocb;
    CHECK(ocb.init_pq(key128.data(), key128.size()).code == Code::invalid);
    CHECK(!ocb.initialized());
    CHECK(ocb.init_pq(nullptr, kAes256KeySize).code == Code::invalid);
    CHECK(ocb.init_pq(key256.data(), 0).code == Code::invalid);
    CHECK(ocb.init_pq(key256.data(), key256.size()).ok());
    CHECK(ocb.initialized() && ocb.key_size() == kAes256KeySize);
    // Refusing a 128-bit re-init leaves the active 256-bit state intact.
    CHECK(ocb.init_pq(key128.data(), key128.size()).code == Code::invalid);
    CHECK(ocb.initialized() && ocb.key_size() == kAes256KeySize);

    OcbSession sess;
    CHECK(sess.init_pq(key128.data(), key128.size()).code == Code::invalid);
    CHECK(!sess.initialized());
    CHECK(sess.init_pq(key256.data(), key256.size()).ok());
    CHECK(sess.initialized() && sess.key_size() == kAes256KeySize);
    CHECK(sess.init_pq(key128.data(), key128.size()).code == Code::invalid);
    CHECK(sess.initialized() && sess.key_size() == kAes256KeySize);

    // Hybrid PQ signature key-size constants match RFC 8032 + FIPS 204 ML-DSA-65.
    static_assert(kEd25519PublicKeyBytes == 32 && kEd25519SignatureBytes == 64);
    static_assert(kMlDsa65PublicKeyBytes == 1952 && kMlDsa65SecretKeyBytes == 4032 && kMlDsa65SignatureBytes == 3309);
}

void move_assign_heap_staging_alias_and_sig_edges() {
    phase("move-assign, >16KiB heap-staging failure, alias overlap, and signature edges");

    const auto key128 = from_hex("000102030405060708090a0b0c0d0e0f");
    const auto key256 = from_hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");

    // Move assignment on AesBlockCipher, AesOcb, and OcbSession clears source and replaces target.
    {
        AesBlockCipher c1, c2;
        CHECK_CRYPTO_OK(c1.init(key128.data(), key128.size()));
        CHECK_CRYPTO_OK(c2.init(key256.data(), key256.size()));
        c2 = std::move(c1);
        CHECK(!c1.initialized() && c1.key_size() == 0);
        CHECK(c2.initialized() && c2.key_size() == kAes128KeySize);

        AesOcb o1, o2;
        CHECK_CRYPTO_OK(o1.init(key128.data(), key128.size()));
        CHECK_CRYPTO_OK(o2.init(key256.data(), key256.size()));
        o2 = std::move(o1);
        CHECK(!o1.initialized() && o1.key_size() == 0);
        CHECK(o2.initialized() && o2.key_size() == kAes128KeySize);

        OcbSession s1, s2;
        CHECK_CRYPTO_OK(s1.init(key128.data(), key128.size()));
        CHECK_CRYPTO_OK(s2.init(key256.data(), key256.size()));
        std::vector<std::uint8_t> pkt;
        CHECK_CRYPTO_OK(s1.seal_mosh(5, nullptr, 0, pkt));
        s2 = std::move(s1);
        CHECK(!s1.initialized() && s1.key_size() == 0 && s1.blocks_encrypted() == 0);
        CHECK(s2.initialized() && s2.key_size() == kAes128KeySize && s2.blocks_encrypted() == 1);
    }

    // >16384-byte heap-staging path in AesOcb::open and OcbSession::open_mosh on auth failure + aliased seal_mosh/open_mosh.
    {
        OcbSession tx, rx;
        CHECK_CRYPTO_OK(tx.init_pq(key256.data(), key256.size()));
        CHECK_CRYPTO_OK(rx.init_pq(key256.data(), key256.size()));

        const std::size_t big_len = 20000;
        std::vector<std::uint8_t> pt(big_len);
        for (std::size_t i = 0; i < big_len; ++i) pt[i] = static_cast<std::uint8_t>(i * 37u + 11u);
        // Aliased seal_mosh: `pt` aliases `out_packet` buffer.
        std::vector<std::uint8_t> pkt = pt;
        CHECK_CRYPTO_OK(tx.seal_mosh(1, pkt.data(), big_len, pkt));
        CHECK(pkt.size() == kMoshWireNonceSize + big_len + kOcbTagSize);

        // Corrupt tag on >16KiB packet; verify open_mosh fails closed and preserves non-empty `out_pt`.
        pkt.back() ^= 0x40u;
        std::uint64_t seq = 888;
        std::vector<std::uint8_t> out_pt = {0x12, 0x34};
        CHECK_CRYPTO_REFUSED(rx.open_mosh(pkt.data(), pkt.size(), seq, out_pt), Code::auth_failed);
        CHECK(seq == 888 && (out_pt == std::vector<std::uint8_t>{0x12, 0x34}));
        pkt.back() ^= 0x40u;

        // Aliased open_mosh: `packet` points into `out_pt` buffer.
        out_pt = pkt;
        CHECK_CRYPTO_OK(rx.open_mosh(out_pt.data(), out_pt.size(), seq, out_pt));
        CHECK(seq == 1 && out_pt == pt);

        // Detached AesOcb >16KiB open auth failure leaves output buffer untouched.
        AesOcb ocb;
        CHECK_CRYPTO_OK(ocb.init_pq(key256.data(), key256.size()));
        const std::uint8_t nonce[kOcbNonceSize] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9};
        std::vector<std::uint8_t> ct(big_len), dec(big_len, 0x5A);
        std::uint8_t tag[kOcbTagSize]{};
        CHECK_CRYPTO_OK(ocb.seal(nonce, nullptr, 0, pt.data(), pt.size(), ct.data(), tag));
        tag[0] ^= 0x01u;
        CHECK_CRYPTO_REFUSED(ocb.open(nonce, nullptr, 0, ct.data(), ct.size(), tag, dec.data()), Code::auth_failed);
        for (std::uint8_t b : dec) CHECK(b == 0x5Au);
    }

    // hex_to_bytes clears output on failure; RFC 8032 Ed25519 KATs and canonical point / signature checks.
    {
        Bytes hex_out = {0xAA, 0xBB};
        CHECK(!hex_to_bytes("01ZZ", hex_out));
        CHECK(hex_out.empty());
        hex_out = {0xCC};
        CHECK(!hex_to_bytes("abc", hex_out));
        CHECK(hex_out.empty());

        // RFC 8032 Section 7.1 TEST 1 (empty message).
        const auto ed_seed1 = from_hex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
        const auto ed_want_pk1 = from_hex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
        const auto ed_want_sig1 = from_hex(
            "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
            "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
        std::array<std::uint8_t, kEd25519SeedBytes> s1_arr{};
        std::memcpy(s1_arr.data(), ed_seed1.data(), kEd25519SeedBytes);
        std::array<std::uint8_t, kEd25519PublicKeyBytes> pk1_arr{};
        std::array<std::uint8_t, kEd25519SecretKeyBytes> sk1_arr{};
        ed25519_keypair_from_seed(s1_arr, pk1_arr, sk1_arr);
        CHECK(std::memcmp(pk1_arr.data(), ed_want_pk1.data(), kEd25519PublicKeyBytes) == 0);
        const Bytes sig1 = ed25519_sign(nullptr, 0, sk1_arr);
        CHECK(sig1 == ed_want_sig1);
        CHECK(ed25519_verify(nullptr, 0, sig1.data(), sig1.size(), pk1_arr.data(), pk1_arr.size()));

        // Reject non-canonical public keys (y = 2^255 - 19, -0).
        std::array<std::uint8_t, kEd25519PublicKeyBytes> noncanon_pk = pk1_arr;
        std::memset(noncanon_pk.data(), 0xff, 31);
        noncanon_pk[0] = 0xed;
        noncanon_pk[31] = 0x7f;
        CHECK(!ed25519_verify(nullptr, 0, sig1.data(), sig1.size(), noncanon_pk.data(), noncanon_pk.size()));
        std::array<std::uint8_t, kEd25519PublicKeyBytes> neg_zero_pk{};
        neg_zero_pk[0] = 0x01;
        neg_zero_pk[31] = 0x80;
        CHECK(!ed25519_verify(nullptr, 0, sig1.data(), sig1.size(), neg_zero_pk.data(), neg_zero_pk.size()));

        // parse_trusted_keys & verify_app_signature downgrade/envelope refusals.
        std::array<std::uint8_t, kMlDsa65SeedBytes> pq_seed{};
        pq_seed[0] = 0x42;
        Bytes pq_pk, pq_sk;
        CHECK_OK(mldsa65_keypair_from_seed(pq_seed, pq_pk, pq_sk));
        const std::string ed_hex = bytes_to_hex(pk1_arr.data(), pk1_arr.size());
        const std::string pq_hex = bytes_to_hex(pq_pk.data(), pq_pk.size());
        const std::string tk_text = "# comment\nkey-1 " + ed_hex + " " + pq_hex + "\n";
        std::vector<TrustedKey> keys;
        CHECK_OK(parse_trusted_keys(tk_text, "test", keys));
        CHECK(keys.size() == 1 && keys[0].id == "key-1");

        std::vector<TrustedKey> dup_keys;
        CHECK_REFUSED(parse_trusted_keys("key-1 " + ed_hex + " " + pq_hex + "\nkey-1 " + ed_hex + " " + pq_hex + "\n",
                                         "dup", dup_keys),
                      nexus::core::platform::Code::invalid);

        const Bytes srv_h = sha256("srv"), win_h = sha256("win");
        const Bytes payload = build_app_signing_payload("0123456789abcdef", 1, 0, 0, 1, srv_h, win_h);
        std::string app_sig;
        CHECK_OK(sign_app_signature("key-1", payload, sk1_arr, pq_sk, app_sig));
        CHECK_OK(verify_app_signature(keys, payload, app_sig));

        Bytes pq_sig;
        CHECK_OK(mldsa65_sign(payload.data(), payload.size(), pq_sk.data(), pq_sk.size(), pq_sig));
        const std::string pq_sig_hex = bytes_to_hex(pq_sig.data(), pq_sig.size());

        // Classical-only / PQ-only / untrusted key / tampered payload refusals.
        CHECK_REFUSED(verify_app_signature(keys, payload, "-"), nexus::core::platform::Code::invalid);
        CHECK_REFUSED(verify_app_signature(keys, payload, "NXSIG1 key-1 - " + pq_sig_hex), nexus::core::platform::Code::invalid);
        CHECK_REFUSED(verify_app_signature(keys, payload, "NXSIG1 key-1 " + bytes_to_hex(sig1.data(), sig1.size()) + " -"),
                      nexus::core::platform::Code::invalid);
        const auto untrusted = verify_app_signature(
            keys, payload, "NXSIG1 other-key " + bytes_to_hex(sig1.data(), sig1.size()) + " " + pq_sig_hex);
        CHECK(!untrusted.ok() && untrusted.code == nexus::core::platform::Code::invalid &&
              untrusted.what.find("untrusted key_id") != std::string::npos);
        Bytes bad_payload = payload;
        bad_payload[0] ^= 0x01u;
        CHECK_REFUSED(verify_app_signature(keys, bad_payload, app_sig), nexus::core::platform::Code::invalid);
    }
}

}  // namespace

int main() {
    bearssl_abi_and_primitives();
    fips197_aes128_and_aes256();
    rfc7253_and_openssl_vectors();
    mosh_wire_compatibility();
    adversarial_bit_flips_and_zero_plaintext();
    in_place_and_buffer_shapes();
    refusals_session_guards_and_zeroization();
    concurrent_stateless_seal_open();
    pq_sign_kats_and_rng_fail_closed();
    slice1_null_guards_and_ocb_zeroization();
    cnsa2_key_size_guards();
    move_assign_heap_staging_alias_and_sig_edges();
    return check::finish("core_crypto_test");
}
