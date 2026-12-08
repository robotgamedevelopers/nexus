#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "crypto/crypto.h"
#include "fuzz_common.h"

namespace nexus::core::fuzz {

struct OcbScratch {
    std::vector<std::uint8_t> key_buf;
    std::vector<std::uint8_t> nonce_buf;
    std::vector<std::uint8_t> ad_buf;
    std::vector<std::uint8_t> pt_buf;
    std::vector<std::uint8_t> ct_buf;
    std::vector<std::uint8_t> tag_buf;
    std::vector<std::uint8_t> pt_out_buf;
    std::vector<std::uint8_t> ip_buf;
    std::vector<std::uint8_t> b_buf;
    std::vector<std::uint8_t> bad_ct;
    std::vector<std::uint8_t> pkt;
    std::vector<std::uint8_t> out_pt;
};

inline OcbScratch& ocb_scratch() {
    thread_local OcbScratch s;
    return s;
}

struct OcbTestCase {
    std::size_t key_len = 32;
    std::size_t nonce_len = 12;
    std::size_t ad_len = 0;
    std::size_t pt_len = 0;
    std::size_t align_key = 0;
    std::size_t align_nonce = 0;
    std::size_t align_ad = 0;
    std::size_t align_pt = 0;
    std::size_t align_ct = 0;
    std::size_t align_tag = 0;
    bool in_place = false;
    bool bundled = false;
    const std::uint8_t* key = nullptr;
    const std::uint8_t* nonce = nullptr;
    const std::uint8_t* ad = nullptr;
    const std::uint8_t* pt = nullptr;
    std::uint8_t tamper_byte = 0;
};

inline void fill_pattern(const std::uint8_t* src, std::size_t src_len, std::uint8_t* dst, std::size_t len,
                         std::uint8_t salt) noexcept {
    if (len == 0) return;
    if (src_len == 0) {
        for (std::size_t i = 0; i < len; ++i) {
            dst[i] = static_cast<std::uint8_t>(i * 131u + salt);
        }
        return;
    }
    const std::size_t copy_n = std::min(src_len, len);
    std::memcpy(dst, src, copy_n);
    for (std::size_t i = copy_n; i < len; ++i) {
        dst[i] = static_cast<std::uint8_t>(src[i % src_len] ^ static_cast<std::uint8_t>(i + salt));
    }
}

inline OcbTestCase parse_ocb_case(const std::uint8_t* data, std::size_t size, OcbScratch& s) {
    OcbTestCase tc;
    ByteReader r(data, size);
    const std::uint8_t flags = r.u8();
    const std::uint8_t nlen_raw = r.u8();
    const std::uint16_t ad_raw = r.u16();
    const std::uint16_t pt_raw = r.u16();
    const std::uint8_t align1 = r.u8();
    const std::uint8_t align2 = r.u8();
    tc.tamper_byte = r.u8(1);
    if (tc.tamper_byte == 0) tc.tamper_byte = 1;

    tc.key_len = (flags & 1u) ? 16u : 32u;
    tc.nonce_len = 1u + (nlen_raw % 15u);
    tc.in_place = (flags & 2u) != 0;
    tc.bundled = (flags & 4u) != 0;

    // ~3% full 0..8192 AAD / 0..16384 PT, ~22% exact boundaries (0..4097), ~75% fast lengths (0..96).
    if ((flags & 0xF8u) == 0xF8u) {
        tc.ad_len = static_cast<std::size_t>(ad_raw) % 8193u;
        tc.pt_len = static_cast<std::size_t>(pt_raw) % 16385u;
    } else if ((flags & 0x38u) == 0x38u) {
        static constexpr std::size_t kBoundaries[] = {0, 1, 15, 16, 17, 31, 32, 33, 63, 64, 65, 255, 512, 1024, 4095, 4096,
                                                      4097, 8192, 16384};
        tc.ad_len = kBoundaries[ad_raw % 18u];
        tc.pt_len = kBoundaries[pt_raw % 19u];
    } else {
        tc.ad_len = static_cast<std::size_t>(ad_raw) % 97u;
        tc.pt_len = static_cast<std::size_t>(pt_raw) % 97u;
    }

    tc.align_key = align1 & 7u;
    tc.align_nonce = (align1 >> 3) & 7u;
    tc.align_ad = (align1 >> 6) & 3u;
    tc.align_pt = align2 & 7u;
    tc.align_ct = (align2 >> 3) & 7u;
    tc.align_tag = (align2 >> 6) & 3u;

    const std::size_t rem_len = r.remaining();
    const std::uint8_t* rem_ptr = rem_len > 0 ? (data + (size - rem_len)) : nullptr;

    s.key_buf.resize(tc.align_key + tc.key_len + 8u);
    s.nonce_buf.resize(tc.align_nonce + tc.nonce_len + 8u);
    s.ad_buf.resize(tc.align_ad + tc.ad_len + 8u);
    s.pt_buf.resize(tc.align_pt + tc.pt_len + 8u);

    fill_pattern(rem_ptr, rem_len, s.key_buf.data() + tc.align_key, tc.key_len, 0x11u);
    fill_pattern(rem_ptr, rem_len, s.nonce_buf.data() + tc.align_nonce, tc.nonce_len, 0x22u);
    fill_pattern(rem_ptr, rem_len, s.ad_buf.data() + tc.align_ad, tc.ad_len, 0x33u);
    fill_pattern(rem_ptr, rem_len, s.pt_buf.data() + tc.align_pt, tc.pt_len, 0x44u);

    tc.key = s.key_buf.data() + tc.align_key;
    tc.nonce = s.nonce_buf.data() + tc.align_nonce;
    tc.ad = tc.ad_len > 0 ? (s.ad_buf.data() + tc.align_ad) : nullptr;
    tc.pt = tc.pt_len > 0 ? (s.pt_buf.data() + tc.align_pt) : nullptr;
    return tc;
}

inline void fuzz_crypto_ocb_core_one(const std::uint8_t* data, std::size_t size,
                                     std::vector<std::uint8_t>* out_ct = nullptr,
                                     std::uint8_t out_tag[16] = nullptr) {
    using namespace nexus::core::crypto;
    OcbScratch& s = ocb_scratch();
    const OcbTestCase tc = parse_ocb_case(data, size, s);

    AesOcb ocb;
    FUZZ_CHECK(ocb.init(tc.key, tc.key_len).ok());

    s.ct_buf.resize(tc.align_ct + tc.pt_len + kOcbTagSize + 8u);
    s.tag_buf.resize(tc.align_tag + kOcbTagSize + 8u);
    s.pt_out_buf.resize(tc.align_pt + tc.pt_len + 8u);

    std::uint8_t* ct = (tc.pt_len > 0 || tc.bundled) ? (s.ct_buf.data() + tc.align_ct) : nullptr;
    std::uint8_t* tag = s.tag_buf.data() + tc.align_tag;
    std::uint8_t* pt_out = tc.pt_len > 0 ? (s.pt_out_buf.data() + tc.align_pt) : nullptr;

    // 1. Out-of-place detached seal + open.
    FUZZ_CHECK(ocb.seal(tc.nonce, tc.nonce_len, tc.ad, tc.ad_len, tc.pt, tc.pt_len, ct, tag).ok());
    FUZZ_CHECK(ocb.open(tc.nonce, tc.nonce_len, tc.ad, tc.ad_len, ct, tc.pt_len, tag, pt_out).ok());
    if (tc.pt_len > 0) FUZZ_CHECK(std::memcmp(pt_out, tc.pt, tc.pt_len) == 0);

    if (out_ct != nullptr) {
        out_ct->assign(ct, ct + tc.pt_len);
    }
    if (out_tag != nullptr) {
        std::memcpy(out_tag, tag, kOcbTagSize);
    }

    // 2. In-place seal + open must produce identical ciphertext, tag, and recovered plaintext.
    if (tc.in_place) {
        s.ip_buf.resize(tc.align_ct + tc.pt_len + kOcbTagSize + 8u);
        std::uint8_t* ip = s.ip_buf.data() + tc.align_ct;
        if (tc.pt_len > 0) std::memcpy(ip, tc.pt, tc.pt_len);
        std::uint8_t ip_tag[kOcbTagSize]{};
        FUZZ_CHECK(ocb.seal(tc.nonce, tc.nonce_len, tc.ad, tc.ad_len, ip, tc.pt_len, ip, ip_tag).ok());
        if (tc.pt_len > 0) FUZZ_CHECK(std::memcmp(ip, ct, tc.pt_len) == 0);
        FUZZ_CHECK(std::memcmp(ip_tag, tag, kOcbTagSize) == 0);
        FUZZ_CHECK(ocb.open(tc.nonce, tc.nonce_len, tc.ad, tc.ad_len, ip, tc.pt_len, ip_tag, ip).ok());
        if (tc.pt_len > 0) FUZZ_CHECK(std::memcmp(ip, tc.pt, tc.pt_len) == 0);
    }

    // 3. Bundled seal_bundled / open_bundled differential against detached.
    if (tc.bundled) {
        s.b_buf.resize(tc.align_ct + tc.pt_len + kOcbTagSize + 8u);
        std::uint8_t* bp = s.b_buf.data() + tc.align_ct;
        FUZZ_CHECK(ocb.seal_bundled(tc.nonce, tc.nonce_len, tc.ad, tc.ad_len, tc.pt, tc.pt_len, bp).ok());
        if (tc.pt_len > 0) FUZZ_CHECK(std::memcmp(bp, ct, tc.pt_len) == 0);
        FUZZ_CHECK(std::memcmp(bp + tc.pt_len, tag, kOcbTagSize) == 0);
        std::size_t got_len = 0;
        s.out_pt.resize(tc.pt_len);
        FUZZ_CHECK(ocb.open_bundled(tc.nonce, tc.nonce_len, tc.ad, tc.ad_len, bp, tc.pt_len + kOcbTagSize,
                                    s.out_pt.empty() ? nullptr : s.out_pt.data(), &got_len)
                       .ok());
        FUZZ_CHECK(got_len == tc.pt_len);
        if (tc.pt_len > 0) FUZZ_CHECK(std::memcmp(s.out_pt.data(), tc.pt, tc.pt_len) == 0);
    }

    // 4. Tampered tag or ciphertext must fail auth_failed and write zero bytes to pt_out.
    {
        std::uint8_t bad_tag[kOcbTagSize]{};
        std::memcpy(bad_tag, tag, kOcbTagSize);
        bad_tag[tc.tamper_byte % kOcbTagSize] ^= tc.tamper_byte;
        if (tc.pt_len > 0) std::memset(pt_out, 0xA5, tc.pt_len);
        Status fail_st = ocb.open(tc.nonce, tc.nonce_len, tc.ad, tc.ad_len, ct, tc.pt_len, bad_tag, pt_out);
        FUZZ_CHECK(fail_st.code == Code::auth_failed);
        for (std::size_t i = 0; i < tc.pt_len; ++i) FUZZ_CHECK(pt_out[i] == 0xA5u);

        if (tc.pt_len > 0) {
            s.bad_ct.assign(ct, ct + tc.pt_len);
            s.bad_ct[tc.tamper_byte % tc.pt_len] ^= tc.tamper_byte;
            std::memset(pt_out, 0x5Au, tc.pt_len);
            Status fail_ct = ocb.open(tc.nonce, tc.nonce_len, tc.ad, tc.ad_len, s.bad_ct.data(), tc.pt_len, tag, pt_out);
            FUZZ_CHECK(fail_ct.code == Code::auth_failed);
            for (std::size_t i = 0; i < tc.pt_len; ++i) FUZZ_CHECK(pt_out[i] == 0x5Au);
        }
    }

    // 5. OcbSession Mosh wire round-trip (sampled when pt_len <= 1024).
    if (tc.pt_len <= 1024u && (tc.tamper_byte & 3u) == 0u) {
        OcbSession sess;
        FUZZ_CHECK(sess.init(tc.key, tc.key_len).ok());
        const std::uint64_t seq = (static_cast<std::uint64_t>(tc.nonce[0]) << 8) | 1ULL;
        FUZZ_CHECK(sess.seal_mosh(seq, tc.pt, tc.pt_len, s.pkt).ok());
        std::uint64_t got_seq = 0;
        FUZZ_CHECK(sess.open_mosh(s.pkt.data(), s.pkt.size(), got_seq, s.out_pt).ok());
        FUZZ_CHECK(got_seq == seq);
        FUZZ_CHECK(s.out_pt.size() == tc.pt_len);
        if (tc.pt_len > 0) FUZZ_CHECK(std::memcmp(s.out_pt.data(), tc.pt, tc.pt_len) == 0);
    }
}

}  // namespace nexus::core::fuzz
