// nexus core, layer 4 crypto: constant-time AES-128/256 block cipher over vendored BearSSL aes_ct64.
#include "crypto/crypto.h"
#include "crypto/internal.h"

#include <cstring>
#include <limits>

extern "C" {
unsigned br_aes_ct64_keysched(std::uint64_t* comp_skey, const void* key, std::size_t key_len);
void br_aes_ct64_skey_expand(std::uint64_t* skey, unsigned num_rounds, const std::uint64_t* comp_skey);
void br_aes_ct64_interleave_in(std::uint64_t* q0, std::uint64_t* q1, const std::uint32_t* w);
void br_aes_ct64_interleave_out(std::uint32_t* w, std::uint64_t q0, std::uint64_t q1);
void br_aes_ct64_ortho(std::uint64_t* q);
void br_aes_ct64_bitslice_encrypt(unsigned num_rounds, const std::uint64_t* skey, std::uint64_t* q);
void br_aes_ct64_bitslice_decrypt(unsigned num_rounds, const std::uint64_t* skey, std::uint64_t* q);
}

namespace nexus::core::crypto {

const char* code_name(Code code) noexcept {
    switch (code) {
        case Code::ok: return "ok";
        case Code::invalid: return "invalid";
        case Code::auth_failed: return "auth_failed";
        case Code::nonce_reused: return "nonce_reused";
        case Code::limit_exceeded: return "limit_exceeded";
    }
    return "unknown";
}

void secure_zero(void* data, std::size_t size) noexcept {
    if (data == nullptr || size == 0) return;
    volatile unsigned char* p = static_cast<volatile unsigned char*>(data);
    while (size > 0 && (reinterpret_cast<std::uintptr_t>(p) & (sizeof(std::uint64_t) - 1u)) != 0u) {
        *p++ = 0;
        --size;
    }
    volatile std::uint64_t* pw = reinterpret_cast<volatile std::uint64_t*>(p);
    while (size >= sizeof(std::uint64_t)) {
        *pw++ = 0;
        size -= sizeof(std::uint64_t);
    }
    p = reinterpret_cast<volatile unsigned char*>(pw);
    while (size-- > 0) {
        *p++ = 0;
    }
}

bool constant_time_equal(const void* a, const void* b, std::size_t size) noexcept {
    if (size == 0) return true;
    if (a == nullptr || b == nullptr) return false;
    const auto* pa = static_cast<const std::uint8_t*>(a);
    const auto* pb = static_cast<const std::uint8_t*>(b);
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < size; ++i) {
        diff = static_cast<std::uint8_t>(diff | static_cast<std::uint8_t>(pa[i] ^ pb[i]));
    }
    // Branchless zero-check: 1 iff diff == 0, 0 otherwise.
    return ((static_cast<std::uint32_t>(diff) - 1u) >> 31) != 0u;
}

AesBlockCipher::AesBlockCipher(AesBlockCipher&& other) noexcept
    : sk_exp_(other.sk_exp_), num_rounds_(other.num_rounds_), key_size_(other.key_size_), initialized_(other.initialized_) {
    other.clear();
}

AesBlockCipher& AesBlockCipher::operator=(AesBlockCipher&& other) noexcept {
    if (this != &other) {
        clear();
        sk_exp_ = other.sk_exp_;
        num_rounds_ = other.num_rounds_;
        key_size_ = other.key_size_;
        initialized_ = other.initialized_;
        other.clear();
    }
    return *this;
}

AesBlockCipher::~AesBlockCipher() { clear(); }

void AesBlockCipher::clear() noexcept {
    secure_zero(sk_exp_.data(), sk_exp_.size() * sizeof(std::uint64_t));
    num_rounds_ = 0;
    key_size_ = 0;
    initialized_ = false;
}

Status AesBlockCipher::init(const std::uint8_t* key, std::size_t key_len) {
    if (key == nullptr) {
        return {Code::invalid, "aes init: null key"};
    }
    if (key_len != kAes128KeySize && key_len != kAes256KeySize) {
        return {Code::invalid, "aes init: key length must be 16 or 32 bytes"};
    }

    alignas(8) std::uint8_t key_copy[kAes256KeySize] = {};
    std::memcpy(key_copy, key, key_len);

    std::uint64_t comp_skey[30] = {};
    const unsigned rounds = br_aes_ct64_keysched(comp_skey, key_copy, key_len);
    secure_zero(key_copy, sizeof(key_copy));
    if (rounds == 0) {
        secure_zero(comp_skey, sizeof(comp_skey));
        return {Code::invalid, "aes init: key schedule failed"};
    }

    clear();
    br_aes_ct64_skey_expand(sk_exp_.data(), rounds, comp_skey);
    secure_zero(comp_skey, sizeof(comp_skey));
    num_rounds_ = rounds;
    key_size_ = key_len;
    initialized_ = true;
    return {Code::ok, {}};
}

Status AesBlockCipher::transform_blocks(const std::uint8_t* in, std::uint8_t* out, std::size_t num_blocks,
                                        bool encrypt) const {
    if (!initialized_) {
        return {Code::invalid, "aes transform: cipher not initialized"};
    }
    if (num_blocks == 0) {
        return {Code::ok, {}};
    }
    if (in == nullptr || out == nullptr) {
        return {Code::invalid, "aes transform: null buffer"};
    }
    if (num_blocks > (std::numeric_limits<std::size_t>::max)() / kAesBlockSize) {
        return {Code::invalid, "aes transform: block count overflow"};
    }
    const std::size_t total_bytes = num_blocks * kAesBlockSize;
    if (in != out && internal::ranges_overlap(in, total_bytes, out, total_bytes)) {
        return {Code::invalid, "aes transform: partial buffer overlap"};
    }

    std::uint64_t q[8] = {};
    std::uint32_t w[4] = {};
    std::size_t offset = 0;
    while (offset < num_blocks) {
        const std::size_t remaining = num_blocks - offset;
        const std::size_t chunk = remaining < 4 ? remaining : 4;
        if (chunk < 4) {
            for (std::size_t i = chunk; i < 4; ++i) {
                q[i] = 0;
                q[i + 4] = 0;
            }
        }
        for (std::size_t i = 0; i < chunk; ++i) {
            const std::uint8_t* src = in + (offset + i) * kAesBlockSize;
            w[0] = internal::load_le32(src);
            w[1] = internal::load_le32(src + 4);
            w[2] = internal::load_le32(src + 8);
            w[3] = internal::load_le32(src + 12);
            br_aes_ct64_interleave_in(&q[i], &q[i + 4], w);
        }
        br_aes_ct64_ortho(q);
        if (encrypt) {
            br_aes_ct64_bitslice_encrypt(num_rounds_, sk_exp_.data(), q);
        } else {
            br_aes_ct64_bitslice_decrypt(num_rounds_, sk_exp_.data(), q);
        }
        br_aes_ct64_ortho(q);
        for (std::size_t i = 0; i < chunk; ++i) {
            br_aes_ct64_interleave_out(w, q[i], q[i + 4]);
            std::uint8_t* dst = out + (offset + i) * kAesBlockSize;
            internal::store_le32(w[0], dst);
            internal::store_le32(w[1], dst + 4);
            internal::store_le32(w[2], dst + 8);
            internal::store_le32(w[3], dst + 12);
        }
        offset += chunk;
    }
    secure_zero(q, sizeof(q));
    secure_zero(w, sizeof(w));
    return {Code::ok, {}};
}

Status AesBlockCipher::encrypt_blocks(const std::uint8_t* in, std::uint8_t* out, std::size_t num_blocks) const {
    return transform_blocks(in, out, num_blocks, true);
}

Status AesBlockCipher::decrypt_blocks(const std::uint8_t* in, std::uint8_t* out, std::size_t num_blocks) const {
    return transform_blocks(in, out, num_blocks, false);
}

Status AesBlockCipher::encrypt_block(const std::uint8_t in[kAesBlockSize], std::uint8_t out[kAesBlockSize]) const {
    return transform_blocks(in, out, 1, true);
}

Status AesBlockCipher::decrypt_block(const std::uint8_t in[kAesBlockSize], std::uint8_t out[kAesBlockSize]) const {
    return transform_blocks(in, out, 1, false);
}

}  // namespace nexus::core::crypto
