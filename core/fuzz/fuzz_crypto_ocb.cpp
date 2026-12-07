#include "fuzz_crypto_ocb.h"

#if defined(NEXUS_FUZZ_HAS_OPENSSL)
#include <openssl/evp.h>

namespace {

struct EvpCtxPair {
    EVP_CIPHER_CTX* enc = nullptr;
    EVP_CIPHER_CTX* dec = nullptr;
    std::vector<std::uint8_t> ossl_ct;
    std::vector<std::uint8_t> ossl_pt;
    EvpCtxPair() : enc(EVP_CIPHER_CTX_new()), dec(EVP_CIPHER_CTX_new()) {}
    ~EvpCtxPair() {
        if (enc) EVP_CIPHER_CTX_free(enc);
        if (dec) EVP_CIPHER_CTX_free(dec);
    }
};

EvpCtxPair& evp_ctx_pair() {
    thread_local EvpCtxPair p;
    return p;
}

void verify_against_openssl(const std::uint8_t* data, std::size_t size) {
    using namespace nexus::core::fuzz;
    OcbScratch& s = ocb_scratch();
    const OcbTestCase tc = parse_ocb_case(data, size, s);

    std::vector<std::uint8_t> ours_ct;
    std::uint8_t ours_tag[16]{};
    fuzz_crypto_ocb_core_one(data, size, &ours_ct, ours_tag);

    const EVP_CIPHER* cipher = (tc.key_len == 16u) ? EVP_aes_128_ocb() : EVP_aes_256_ocb();
    FUZZ_CHECK(cipher != nullptr);

    EvpCtxPair& ctxs = evp_ctx_pair();
    FUZZ_CHECK(ctxs.enc != nullptr && ctxs.dec != nullptr);

    // OpenSSL EVP encrypt
    ctxs.ossl_ct.resize(tc.pt_len + 16u);
    std::uint8_t ossl_tag[16]{};
    {
        FUZZ_CHECK(EVP_CIPHER_CTX_reset(ctxs.enc) == 1);
        FUZZ_CHECK(EVP_EncryptInit_ex(ctxs.enc, cipher, nullptr, nullptr, nullptr) == 1);
        FUZZ_CHECK(EVP_CIPHER_CTX_ctrl(ctxs.enc, EVP_CTRL_AEAD_SET_IVLEN, static_cast<int>(tc.nonce_len), nullptr) == 1);
        FUZZ_CHECK(EVP_CIPHER_CTX_ctrl(ctxs.enc, EVP_CTRL_AEAD_SET_TAG, 16, nullptr) == 1);
        FUZZ_CHECK(EVP_EncryptInit_ex(ctxs.enc, nullptr, nullptr, tc.key, tc.nonce) == 1);
        if (tc.ad_len > 0) {
            int adl = 0;
            FUZZ_CHECK(EVP_EncryptUpdate(ctxs.enc, nullptr, &adl, tc.ad, static_cast<int>(tc.ad_len)) == 1);
        }
        int outl = 0;
        if (tc.pt_len > 0) {
            FUZZ_CHECK(EVP_EncryptUpdate(ctxs.enc, ctxs.ossl_ct.data(), &outl, tc.pt, static_cast<int>(tc.pt_len)) == 1);
        }
        int tmpl = 0;
        FUZZ_CHECK(EVP_EncryptFinal_ex(ctxs.enc, ctxs.ossl_ct.data() + outl, &tmpl) == 1);
        FUZZ_CHECK(static_cast<std::size_t>(outl + tmpl) == tc.pt_len);
        FUZZ_CHECK(EVP_CIPHER_CTX_ctrl(ctxs.enc, EVP_CTRL_AEAD_GET_TAG, 16, ossl_tag) == 1);
    }

    if (tc.pt_len > 0) {
        FUZZ_CHECK(std::memcmp(ours_ct.data(), ctxs.ossl_ct.data(), tc.pt_len) == 0);
    }
    FUZZ_CHECK(std::memcmp(ours_tag, ossl_tag, 16) == 0);

    // OpenSSL EVP decrypt (valid + tampered)
    ctxs.ossl_pt.resize(tc.pt_len + 16u);
    {
        FUZZ_CHECK(EVP_CIPHER_CTX_reset(ctxs.dec) == 1);
        FUZZ_CHECK(EVP_DecryptInit_ex(ctxs.dec, cipher, nullptr, nullptr, nullptr) == 1);
        FUZZ_CHECK(EVP_CIPHER_CTX_ctrl(ctxs.dec, EVP_CTRL_AEAD_SET_IVLEN, static_cast<int>(tc.nonce_len), nullptr) == 1);
        FUZZ_CHECK(EVP_CIPHER_CTX_ctrl(ctxs.dec, EVP_CTRL_AEAD_SET_TAG, 16, ours_tag) == 1);
        FUZZ_CHECK(EVP_DecryptInit_ex(ctxs.dec, nullptr, nullptr, tc.key, tc.nonce) == 1);
        if (tc.ad_len > 0) {
            int adl = 0;
            FUZZ_CHECK(EVP_DecryptUpdate(ctxs.dec, nullptr, &adl, tc.ad, static_cast<int>(tc.ad_len)) == 1);
        }
        int outl = 0;
        if (tc.pt_len > 0) {
            FUZZ_CHECK(EVP_DecryptUpdate(ctxs.dec, ctxs.ossl_pt.data(), &outl, ours_ct.data(), static_cast<int>(tc.pt_len)) == 1);
        }
        int tmpl = 0;
        FUZZ_CHECK(EVP_DecryptFinal_ex(ctxs.dec, ctxs.ossl_pt.data() + outl, &tmpl) == 1);
        FUZZ_CHECK(static_cast<std::size_t>(outl + tmpl) == tc.pt_len);
        if (tc.pt_len > 0) FUZZ_CHECK(std::memcmp(ctxs.ossl_pt.data(), tc.pt, tc.pt_len) == 0);
    }

    {
        std::uint8_t bad_tag[16]{};
        std::memcpy(bad_tag, ours_tag, 16);
        bad_tag[tc.tamper_byte % 16u] ^= tc.tamper_byte;
        FUZZ_CHECK(EVP_CIPHER_CTX_reset(ctxs.dec) == 1);
        FUZZ_CHECK(EVP_DecryptInit_ex(ctxs.dec, cipher, nullptr, nullptr, nullptr) == 1);
        FUZZ_CHECK(EVP_CIPHER_CTX_ctrl(ctxs.dec, EVP_CTRL_AEAD_SET_IVLEN, static_cast<int>(tc.nonce_len), nullptr) == 1);
        FUZZ_CHECK(EVP_CIPHER_CTX_ctrl(ctxs.dec, EVP_CTRL_AEAD_SET_TAG, 16, bad_tag) == 1);
        FUZZ_CHECK(EVP_DecryptInit_ex(ctxs.dec, nullptr, nullptr, tc.key, tc.nonce) == 1);
        if (tc.ad_len > 0) {
            int adl = 0;
            FUZZ_CHECK(EVP_DecryptUpdate(ctxs.dec, nullptr, &adl, tc.ad, static_cast<int>(tc.ad_len)) == 1);
        }
        int outl = 0;
        if (tc.pt_len > 0) {
            FUZZ_CHECK(EVP_DecryptUpdate(ctxs.dec, ctxs.ossl_pt.data(), &outl, ours_ct.data(), static_cast<int>(tc.pt_len)) == 1);
        }
        int tmpl = 0;
        FUZZ_CHECK(EVP_DecryptFinal_ex(ctxs.dec, ctxs.ossl_pt.data() + outl, &tmpl) <= 0);
    }
}

}  // namespace
#endif

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
#if defined(NEXUS_FUZZ_HAS_OPENSSL)
    verify_against_openssl(data, size);
#else
    nexus::core::fuzz::fuzz_crypto_ocb_core_one(data, size);
#endif
    return 0;
}
