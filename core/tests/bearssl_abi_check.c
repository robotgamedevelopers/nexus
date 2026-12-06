/* Compile-time ABI check verifying that core/crypto/aes.cpp's extern "C" BearSSL aes_ct64 declarations
 * match BearSSL's inner.h signatures verbatim, plus a direct BearSSL 4-block CBC-ECB consistency check. */
#include "inner.h"

#include <string.h>

typedef unsigned (*keysched_fn)(uint64_t*, const void*, size_t);
typedef void (*skey_expand_fn)(uint64_t*, unsigned, const uint64_t*);
typedef void (*interleave_in_fn)(uint64_t*, uint64_t*, const uint32_t*);
typedef void (*interleave_out_fn)(uint32_t*, uint64_t, uint64_t);
typedef void (*ortho_fn)(uint64_t*);
typedef void (*bitslice_fn)(unsigned, const uint64_t*, uint64_t*);

int nexus_core_bearssl_abi_smoke(void) {
    keysched_fn f1 = &br_aes_ct64_keysched;
    skey_expand_fn f2 = &br_aes_ct64_skey_expand;
    interleave_in_fn f3 = &br_aes_ct64_interleave_in;
    interleave_out_fn f4 = &br_aes_ct64_interleave_out;
    ortho_fn f5 = &br_aes_ct64_ortho;
    bitslice_fn f6 = &br_aes_ct64_bitslice_encrypt;
    bitslice_fn f7 = &br_aes_ct64_bitslice_decrypt;
    if (!f1 || !f2 || !f3 || !f4 || !f5 || !f6 || !f7) return 0;

    /* Verify public BearSSL CBC encrypt + decrypt round-trip (4 blocks so all bitslice lanes are initialized,
     * with block 0 matching FIPS-197 Appendix C.1 under a zero IV). */
    const unsigned char key[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    const unsigned char pt[64] = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
        0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f,
        0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f,
    };
    const unsigned char want_blk0[16] = {0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
                                         0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
    unsigned char buf[64];
    unsigned char iv[16];
    br_aes_ct64_cbcenc_keys enc;
    br_aes_ct64_cbcdec_keys dec;

    memcpy(buf, pt, 64);
    memset(iv, 0, 16);
    br_aes_ct64_cbcenc_init(&enc, key, sizeof(key));
    br_aes_ct64_cbcenc_run(&enc, iv, buf, 64);
    if (memcmp(buf, want_blk0, 16) != 0) return 0;

    memset(iv, 0, 16);
    br_aes_ct64_cbcdec_init(&dec, key, sizeof(key));
    br_aes_ct64_cbcdec_run(&dec, iv, buf, 64);
    return memcmp(buf, pt, 64) == 0 ? 1 : 0;
}
