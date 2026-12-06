// nexus core, layer 4 crypto: constant-time RFC 7253 AES-OCB3 (128/256-bit keys, 16-byte tag, 1..15-byte nonces).
#include "crypto/crypto.h"
#include "crypto/internal.h"

#include <cstring>
#include <limits>

namespace nexus::core::crypto {

namespace {

using Block = AesOcb::Block;

Block load_block(const std::uint8_t* p) noexcept {
    return {internal::load_be64(p), internal::load_be64(p + 8)};
}

void store_block(const Block& b, std::uint8_t* p) noexcept {
    internal::store_be64(b.hi, p);
    internal::store_be64(b.lo, p + 8);
}

Block xor_block(const Block& a, const Block& b) noexcept { return {a.hi ^ b.hi, a.lo ^ b.lo}; }

Block double_block(const Block& b) noexcept {
    // GF(2^128) multiplication by x modulo x^128 + x^7 + x^2 + x + 1, branchless unsigned arithmetic.
    const std::uint64_t carry = std::uint64_t{0} - (b.hi >> 63);
    return {(b.hi << 1) | (b.lo >> 63), (b.lo << 1) ^ (carry & std::uint64_t{0x87})};
}

unsigned count_trailing_zeros(std::size_t n) noexcept {
    unsigned tz = 0;
    while ((n & std::size_t{1}) == 0) {
        n >>= 1;
        ++tz;
    }
    return tz;
}

class ScrubGuard {
public:
    ScrubGuard(void* data, std::size_t size) noexcept : data_(data), size_(size) {}
    ScrubGuard(const ScrubGuard&) = delete;
    ScrubGuard& operator=(const ScrubGuard&) = delete;
    ~ScrubGuard() { secure_zero(data_, size_); }

private:
    void* data_;
    std::size_t size_;
};

bool nonce_strictly_greater(const std::uint8_t candidate[kOcbNonceSize],
                            const std::uint8_t prev[kOcbNonceSize]) noexcept {
    for (std::size_t i = 0; i < kOcbNonceSize; ++i) {
        if (candidate[i] != prev[i]) return candidate[i] > prev[i];
    }
    return false;
}

std::uint64_t blocks_for_plaintext(std::size_t pt_len) noexcept {
    if (pt_len == 0) return 1;
    return static_cast<std::uint64_t>((pt_len - 1) / kAesBlockSize + 1);
}

Status validate_aead_args(const char* op, bool initialized, const std::uint8_t* nonce, std::size_t nonce_len,
                          const std::uint8_t* ad, std::size_t ad_len, const std::uint8_t* in, std::size_t len,
                          const std::uint8_t* tag, const std::uint8_t* out) {
    if (!initialized) return {Code::invalid, std::string(op) + ": context not initialized"};
    if (nonce == nullptr || nonce_len < kOcbMinNonceSize || nonce_len > kOcbMaxNonceSize) {
        return {Code::invalid, std::string(op) + ": nonce length must be 1..15 bytes"};
    }
    if (ad_len > 0 && ad == nullptr) return {Code::invalid, std::string(op) + ": null associated data"};
    if (tag == nullptr) return {Code::invalid, std::string(op) + ": null tag"};
    if (len > 0 && (in == nullptr || out == nullptr)) return {Code::invalid, std::string(op) + ": null data buffer"};
    if (len > 0 && out != in && internal::ranges_overlap(in, len, out, len)) {
        return {Code::invalid, std::string(op) + ": partial buffer overlap"};
    }
    return {Code::ok, {}};
}

}  // namespace

void make_mosh_nonce(std::uint64_t direction_seq, std::uint8_t out_nonce[kOcbNonceSize]) noexcept {
    if (out_nonce == nullptr) return;
    std::memset(out_nonce, 0, 4);
    internal::store_be64(direction_seq, out_nonce + 4);
}

void make_mosh_nonce(const std::uint8_t wire_nonce[kMoshWireNonceSize],
                     std::uint8_t out_nonce[kOcbNonceSize]) noexcept {
    if (wire_nonce == nullptr || out_nonce == nullptr) return;
    std::memset(out_nonce, 0, 4);
    std::memcpy(out_nonce + 4, wire_nonce, kMoshWireNonceSize);
}

std::uint64_t mosh_nonce_value(const std::uint8_t nonce[kOcbNonceSize]) noexcept {
    if (nonce == nullptr) return 0;
    return internal::load_be64(nonce + 4);
}

AesOcb::AesOcb(AesOcb&& other) noexcept
    : cipher_(std::move(other.cipher_)), l_star_(other.l_star_), l_dollar_(other.l_dollar_), l_table_(other.l_table_) {
    secure_zero(&other.l_star_, sizeof(other.l_star_));
    secure_zero(&other.l_dollar_, sizeof(other.l_dollar_));
    secure_zero(other.l_table_.data(), other.l_table_.size() * sizeof(Block));
}

AesOcb& AesOcb::operator=(AesOcb&& other) noexcept {
    if (this != &other) {
        clear();
        cipher_ = std::move(other.cipher_);
        l_star_ = other.l_star_;
        l_dollar_ = other.l_dollar_;
        l_table_ = other.l_table_;
        secure_zero(&other.l_star_, sizeof(other.l_star_));
        secure_zero(&other.l_dollar_, sizeof(other.l_dollar_));
        secure_zero(other.l_table_.data(), other.l_table_.size() * sizeof(Block));
    }
    return *this;
}

AesOcb::~AesOcb() { clear(); }

void AesOcb::clear() noexcept {
    cipher_.clear();
    secure_zero(&l_star_, sizeof(l_star_));
    secure_zero(&l_dollar_, sizeof(l_dollar_));
    secure_zero(l_table_.data(), l_table_.size() * sizeof(Block));
}

Status AesOcb::init(const std::uint8_t* key, std::size_t key_len) {
    AesBlockCipher tmp_cipher;
    Status s = tmp_cipher.init(key, key_len);
    if (!s.ok()) return s;

    std::uint8_t zero[kAesBlockSize] = {};
    std::uint8_t l_star_bytes[kAesBlockSize] = {};
    ScrubGuard guard_lstar(l_star_bytes, sizeof(l_star_bytes));

    s = tmp_cipher.encrypt_block(zero, l_star_bytes);
    if (!s.ok()) return s;

    Block star = load_block(l_star_bytes);
    Block dollar = double_block(star);
    std::array<Block, kLTableSize> table{};
    table[0] = double_block(dollar);
    for (std::size_t i = 1; i < kLTableSize; ++i) {
        table[i] = double_block(table[i - 1]);
    }

    clear();
    cipher_ = std::move(tmp_cipher);
    l_star_ = star;
    l_dollar_ = dollar;
    l_table_ = table;

    secure_zero(&star, sizeof(star));
    secure_zero(&dollar, sizeof(dollar));
    secure_zero(table.data(), table.size() * sizeof(Block));
    return {Code::ok, {}};
}

Block AesOcb::get_l(std::size_t tz) const noexcept {
    if (tz < kLTableSize) return l_table_[tz];
    Block cur = l_table_[kLTableSize - 1];
    for (std::size_t i = kLTableSize; i <= tz; ++i) {
        cur = double_block(cur);
    }
    return cur;
}

Status AesOcb::initial_offset(const std::uint8_t* nonce, std::size_t nonce_len, Block& out) const {
    std::uint8_t nonce_block[kAesBlockSize] = {};
    std::uint8_t ktop[kAesBlockSize] = {};
    ScrubGuard guard_nb(nonce_block, sizeof(nonce_block));
    ScrubGuard guard_ktop(ktop, sizeof(ktop));

    nonce_block[0] = static_cast<std::uint8_t>(((kOcbTagSize * 8u) % 128u) << 1);
    nonce_block[15 - nonce_len] = static_cast<std::uint8_t>(nonce_block[15 - nonce_len] | 0x01u);
    std::memcpy(nonce_block + (kAesBlockSize - nonce_len), nonce, nonce_len);

    const unsigned bottom = static_cast<unsigned>(nonce_block[15] & 0x3Fu);
    nonce_block[15] = static_cast<std::uint8_t>(nonce_block[15] & 0xC0u);

    const Status s = cipher_.encrypt_block(nonce_block, ktop);
    if (!s.ok()) return s;

    const std::uint64_t s0 = internal::load_be64(ktop);
    const std::uint64_t s1 = internal::load_be64(ktop + 8);
    const std::uint64_t s2 = s0 ^ ((s0 << 8) | (s1 >> 56));
    // Two-step shift ((x >> 1) >> (63 - bottom)) avoids undefined shift-by-64 when bottom == 0.
    out.hi = (s0 << bottom) | ((s1 >> 1) >> (63u - bottom));
    out.lo = (s1 << bottom) | ((s2 >> 1) >> (63u - bottom));
    return {Code::ok, {}};
}

Status AesOcb::hash_ad(const std::uint8_t* ad, std::size_t ad_len, Block& out) const {
    out = {};
    if (ad_len == 0) return {Code::ok, {}};

    Block offset{};
    Block sum{};
    std::uint8_t batch[4 * kAesBlockSize] = {};
    ScrubGuard guard_off(&offset, sizeof(offset));
    ScrubGuard guard_sum(&sum, sizeof(sum));
    ScrubGuard guard_batch(batch, sizeof(batch));

    const std::size_t full_blocks = ad_len / kAesBlockSize;
    std::size_t block_idx = 0;
    while (block_idx < full_blocks) {
        const std::size_t remaining = full_blocks - block_idx;
        const std::size_t chunk = remaining < 4 ? remaining : 4;
        for (std::size_t k = 0; k < chunk; ++k) {
            offset = xor_block(offset, get_l(count_trailing_zeros(block_idx + k + 1)));
            const Block a = load_block(ad + (block_idx + k) * kAesBlockSize);
            store_block(xor_block(a, offset), batch + k * kAesBlockSize);
        }
        const Status s = cipher_.encrypt_blocks(batch, batch, chunk);
        if (!s.ok()) return s;
        for (std::size_t k = 0; k < chunk; ++k) {
            sum = xor_block(sum, load_block(batch + k * kAesBlockSize));
        }
        block_idx += chunk;
    }

    const std::size_t rem = ad_len % kAesBlockSize;
    if (rem > 0) {
        offset = xor_block(offset, l_star_);
        std::uint8_t pad_blk[kAesBlockSize] = {};
        ScrubGuard guard_pad(pad_blk, sizeof(pad_blk));
        std::memcpy(pad_blk, ad + full_blocks * kAesBlockSize, rem);
        pad_blk[rem] = 0x80u;
        store_block(xor_block(load_block(pad_blk), offset), batch);
        const Status s = cipher_.encrypt_blocks(batch, batch, 1);
        if (!s.ok()) return s;
        sum = xor_block(sum, load_block(batch));
    }

    out = sum;
    return {Code::ok, {}};
}

Status AesOcb::process_partial(const std::uint8_t* in_tail, std::size_t rem, bool encrypt, Block& offset,
                               Block& checksum, std::uint8_t* out_tail) const {
    offset = xor_block(offset, l_star_);
    std::uint8_t in_blk[kAesBlockSize] = {};
    std::uint8_t pad_bytes[kAesBlockSize] = {};
    std::uint8_t padded_pt[kAesBlockSize] = {};
    ScrubGuard guard_in(in_blk, sizeof(in_blk));
    ScrubGuard guard_pad(pad_bytes, sizeof(pad_bytes));
    ScrubGuard guard_ppt(padded_pt, sizeof(padded_pt));

    store_block(offset, in_blk);
    const Status s = cipher_.encrypt_blocks(in_blk, pad_bytes, 1);
    if (!s.ok()) return s;

    std::uint8_t tmp_in[kAesBlockSize] = {};
    ScrubGuard guard_tmp(tmp_in, sizeof(tmp_in));
    std::memcpy(tmp_in, in_tail, rem);
    for (std::size_t j = 0; j < rem; ++j) {
        const std::uint8_t x = static_cast<std::uint8_t>(tmp_in[j] ^ pad_bytes[j]);
        out_tail[j] = x;
        padded_pt[j] = encrypt ? tmp_in[j] : x;
    }
    padded_pt[rem] = 0x80u;
    checksum = xor_block(checksum, load_block(padded_pt));
    return {Code::ok, {}};
}

Status AesOcb::compute_tag(const Block& checksum, const Block& offset, const Block& ad_hash,
                           std::uint8_t out_tag[kOcbTagSize]) const {
    std::uint8_t blk[kAesBlockSize] = {};
    ScrubGuard guard_blk(blk, sizeof(blk));
    store_block(xor_block(xor_block(checksum, offset), l_dollar_), blk);
    const Status s = cipher_.encrypt_blocks(blk, blk, 1);
    if (!s.ok()) return s;
    store_block(xor_block(load_block(blk), ad_hash), out_tag);
    return {Code::ok, {}};
}

Status AesOcb::seal(const std::uint8_t* nonce, std::size_t nonce_len, const std::uint8_t* ad, std::size_t ad_len,
                    const std::uint8_t* pt, std::size_t pt_len, std::uint8_t* ct,
                    std::uint8_t out_tag[kOcbTagSize]) const {
    Status s = validate_aead_args("ocb seal", initialized(), nonce, nonce_len, ad, ad_len, pt, pt_len, out_tag, ct);
    if (!s.ok()) return s;
    if (pt_len > 0 && internal::ranges_overlap(ct, pt_len, out_tag, kOcbTagSize)) {
        return {Code::invalid, "ocb seal: output tag overlaps ciphertext"};
    }

    Block ad_hash{};
    Block offset{};
    Block checksum{};
    Block offsets[4]{};
    std::uint8_t batch[4 * kAesBlockSize] = {};
    ScrubGuard guard_ad(&ad_hash, sizeof(ad_hash));
    ScrubGuard guard_off(&offset, sizeof(offset));
    ScrubGuard guard_sum(&checksum, sizeof(checksum));
    ScrubGuard guard_offs(offsets, sizeof(offsets));
    ScrubGuard guard_batch(batch, sizeof(batch));

    // Hash AD and derive Offset_0 before writing `ct` so `ad == ct` or `nonce == ct` in-place reuse is safe.
    s = hash_ad(ad, ad_len, ad_hash);
    if (!s.ok()) return s;
    s = initial_offset(nonce, nonce_len, offset);
    if (!s.ok()) return s;

    const std::size_t full_blocks = pt_len / kAesBlockSize;
    std::size_t block_idx = 0;
    while (block_idx < full_blocks) {
        const std::size_t remaining = full_blocks - block_idx;
        const std::size_t chunk = remaining < 4 ? remaining : 4;
        for (std::size_t k = 0; k < chunk; ++k) {
            const Block p = load_block(pt + (block_idx + k) * kAesBlockSize);
            checksum = xor_block(checksum, p);
            offset = xor_block(offset, get_l(count_trailing_zeros(block_idx + k + 1)));
            offsets[k] = offset;
            store_block(xor_block(p, offset), batch + k * kAesBlockSize);
        }
        s = cipher_.encrypt_blocks(batch, batch, chunk);
        if (!s.ok()) return s;
        for (std::size_t k = 0; k < chunk; ++k) {
            store_block(xor_block(load_block(batch + k * kAesBlockSize), offsets[k]),
                        ct + (block_idx + k) * kAesBlockSize);
        }
        block_idx += chunk;
    }

    const std::size_t rem = pt_len % kAesBlockSize;
    if (rem > 0) {
        s = process_partial(pt + full_blocks * kAesBlockSize, rem, true, offset, checksum,
                            ct + full_blocks * kAesBlockSize);
        if (!s.ok()) return s;
    }
    return compute_tag(checksum, offset, ad_hash, out_tag);
}

Status AesOcb::seal(const std::uint8_t nonce[kOcbNonceSize], const std::uint8_t* ad, std::size_t ad_len,
                    const std::uint8_t* pt, std::size_t pt_len, std::uint8_t* ct,
                    std::uint8_t out_tag[kOcbTagSize]) const {
    return seal(nonce, kOcbNonceSize, ad, ad_len, pt, pt_len, ct, out_tag);
}

Status AesOcb::open(const std::uint8_t* nonce, std::size_t nonce_len, const std::uint8_t* ad, std::size_t ad_len,
                    const std::uint8_t* ct, std::size_t ct_len, const std::uint8_t tag[kOcbTagSize],
                    std::uint8_t* pt) const {
    Status s = validate_aead_args("ocb open", initialized(), nonce, nonce_len, ad, ad_len, ct, ct_len, tag, pt);
    if (!s.ok()) return s;

    Block ad_hash{};
    Block offset{};
    Block checksum{};
    Block offsets[4]{};
    std::uint8_t batch[4 * kAesBlockSize] = {};
    std::uint8_t expected_tag[kOcbTagSize] = {};
    ScrubGuard guard_ad(&ad_hash, sizeof(ad_hash));
    ScrubGuard guard_off(&offset, sizeof(offset));
    ScrubGuard guard_sum(&checksum, sizeof(checksum));
    ScrubGuard guard_offs(offsets, sizeof(offsets));
    ScrubGuard guard_batch(batch, sizeof(batch));
    ScrubGuard guard_tag(expected_tag, sizeof(expected_tag));

    s = hash_ad(ad, ad_len, ad_hash);
    if (!s.ok()) return s;
    s = initial_offset(nonce, nonce_len, offset);
    if (!s.ok()) return s;

    // Decrypted plaintext stays in a scrubbed staging buffer until constant-time tag verification succeeds,
    // ensuring zero plaintext output is ever written on authentication failure.
    std::array<std::uint8_t, 16384> stack_plain{};
    std::vector<std::uint8_t> heap_plain;
    std::uint8_t* plain_ptr = stack_plain.data();
    if (ct_len > stack_plain.size()) {
        heap_plain.resize(ct_len);
        plain_ptr = heap_plain.data();
    }
    ScrubGuard guard_stack(stack_plain.data(), ct_len <= stack_plain.size() ? ct_len : 0);
    ScrubGuard guard_heap(heap_plain.data(), heap_plain.size());

    const std::size_t full_blocks = ct_len / kAesBlockSize;
    std::size_t block_idx = 0;
    while (block_idx < full_blocks) {
        const std::size_t remaining = full_blocks - block_idx;
        const std::size_t chunk = remaining < 4 ? remaining : 4;
        for (std::size_t k = 0; k < chunk; ++k) {
            const Block c = load_block(ct + (block_idx + k) * kAesBlockSize);
            offset = xor_block(offset, get_l(count_trailing_zeros(block_idx + k + 1)));
            offsets[k] = offset;
            store_block(xor_block(c, offset), batch + k * kAesBlockSize);
        }
        s = cipher_.decrypt_blocks(batch, batch, chunk);
        if (!s.ok()) return s;
        for (std::size_t k = 0; k < chunk; ++k) {
            const Block p = xor_block(load_block(batch + k * kAesBlockSize), offsets[k]);
            checksum = xor_block(checksum, p);
            store_block(p, plain_ptr + (block_idx + k) * kAesBlockSize);
        }
        block_idx += chunk;
    }

    const std::size_t rem = ct_len % kAesBlockSize;
    if (rem > 0) {
        s = process_partial(ct + full_blocks * kAesBlockSize, rem, false, offset, checksum,
                            plain_ptr + full_blocks * kAesBlockSize);
        if (!s.ok()) return s;
    }

    s = compute_tag(checksum, offset, ad_hash, expected_tag);
    if (!s.ok()) return s;
    if (!constant_time_equal(expected_tag, tag, kOcbTagSize)) {
        return {Code::auth_failed, "ocb open: authentication tag mismatch"};
    }
    if (ct_len > 0) {
        std::memcpy(pt, plain_ptr, ct_len);
    }
    return {Code::ok, {}};
}

Status AesOcb::open(const std::uint8_t nonce[kOcbNonceSize], const std::uint8_t* ad, std::size_t ad_len,
                    const std::uint8_t* ct, std::size_t ct_len, const std::uint8_t tag[kOcbTagSize],
                    std::uint8_t* pt) const {
    return open(nonce, kOcbNonceSize, ad, ad_len, ct, ct_len, tag, pt);
}

Status AesOcb::seal_bundled(const std::uint8_t* nonce, std::size_t nonce_len, const std::uint8_t* ad,
                            std::size_t ad_len, const std::uint8_t* pt, std::size_t pt_len,
                            std::uint8_t* out_ct_and_tag) const {
    if (out_ct_and_tag == nullptr) return {Code::invalid, "ocb seal_bundled: null output buffer"};
    if (pt_len > (std::numeric_limits<std::size_t>::max)() - kOcbTagSize) {
        return {Code::invalid, "ocb seal_bundled: length overflow"};
    }
    return seal(nonce, nonce_len, ad, ad_len, pt, pt_len, out_ct_and_tag, out_ct_and_tag + pt_len);
}

Status AesOcb::open_bundled(const std::uint8_t* nonce, std::size_t nonce_len, const std::uint8_t* ad,
                            std::size_t ad_len, const std::uint8_t* ct_and_tag, std::size_t total_len,
                            std::uint8_t* pt, std::size_t* out_pt_len) const {
    if (ct_and_tag == nullptr) return {Code::invalid, "ocb open_bundled: null input buffer"};
    if (total_len < kOcbTagSize) return {Code::invalid, "ocb open_bundled: ciphertext shorter than 16-byte tag"};
    const std::size_t body_len = total_len - kOcbTagSize;
    const Status s = open(nonce, nonce_len, ad, ad_len, ct_and_tag, body_len, ct_and_tag + body_len, pt);
    if (s.ok() && out_pt_len != nullptr) {
        *out_pt_len = body_len;
    }
    return s;
}

OcbSession::OcbSession(OcbSession&& other) noexcept
    : ocb_(std::move(other.ocb_)), last_tx_nonce_(other.last_tx_nonce_), has_tx_nonce_(other.has_tx_nonce_),
      blocks_encrypted_(other.blocks_encrypted_) {
    secure_zero(other.last_tx_nonce_.data(), other.last_tx_nonce_.size());
    other.has_tx_nonce_ = false;
    other.blocks_encrypted_ = 0;
}

OcbSession& OcbSession::operator=(OcbSession&& other) noexcept {
    if (this != &other) {
        clear();
        ocb_ = std::move(other.ocb_);
        last_tx_nonce_ = other.last_tx_nonce_;
        has_tx_nonce_ = other.has_tx_nonce_;
        blocks_encrypted_ = other.blocks_encrypted_;
        secure_zero(other.last_tx_nonce_.data(), other.last_tx_nonce_.size());
        other.has_tx_nonce_ = false;
        other.blocks_encrypted_ = 0;
    }
    return *this;
}

OcbSession::~OcbSession() { clear(); }

void OcbSession::clear() noexcept {
    ocb_.clear();
    secure_zero(last_tx_nonce_.data(), last_tx_nonce_.size());
    has_tx_nonce_ = false;
    blocks_encrypted_ = 0;
}

Status OcbSession::init(const std::uint8_t* key, std::size_t key_len) {
    AesOcb tmp;
    const Status s = tmp.init(key, key_len);
    if (!s.ok()) return s;
    clear();
    ocb_ = std::move(tmp);
    return {Code::ok, {}};
}

Status OcbSession::seal(const std::uint8_t nonce[kOcbNonceSize], const std::uint8_t* ad, std::size_t ad_len,
                        const std::uint8_t* pt, std::size_t pt_len, std::uint8_t* ct,
                        std::uint8_t out_tag[kOcbTagSize]) {
    const Status arg_status =
        validate_aead_args("ocb session seal", initialized(), nonce, kOcbNonceSize, ad, ad_len, pt, pt_len, out_tag, ct);
    if (!arg_status.ok()) return arg_status;

    if (has_tx_nonce_ && !nonce_strictly_greater(nonce, last_tx_nonce_.data())) {
        return {Code::nonce_reused, "ocb session seal: transmit nonce must strictly increase"};
    }
    const std::uint64_t msg_blocks = blocks_for_plaintext(pt_len);
    if (msg_blocks > kMaxSessionBlocks || blocks_encrypted_ > kMaxSessionBlocks - msg_blocks) {
        return {Code::limit_exceeded, "ocb session seal: session block limit (2^47) reached"};
    }

    const Status s = ocb_.seal(nonce, kOcbNonceSize, ad, ad_len, pt, pt_len, ct, out_tag);
    if (!s.ok()) return s;

    std::memcpy(last_tx_nonce_.data(), nonce, kOcbNonceSize);
    has_tx_nonce_ = true;
    blocks_encrypted_ += msg_blocks;
    return {Code::ok, {}};
}

Status OcbSession::open(const std::uint8_t nonce[kOcbNonceSize], const std::uint8_t* ad, std::size_t ad_len,
                        const std::uint8_t* ct, std::size_t ct_len, const std::uint8_t tag[kOcbTagSize],
                        std::uint8_t* pt) const {
    return ocb_.open(nonce, kOcbNonceSize, ad, ad_len, ct, ct_len, tag, pt);
}

Status OcbSession::seal_mosh(std::uint64_t direction_seq, const std::uint8_t* pt, std::size_t pt_len,
                             std::vector<std::uint8_t>& out_packet) {
    if (!initialized()) return {Code::invalid, "ocb session seal_mosh: session not initialized"};
    if (pt_len > 0 && pt == nullptr) return {Code::invalid, "ocb session seal_mosh: null plaintext"};
    if (pt_len > (std::numeric_limits<std::size_t>::max)() - kMoshWireNonceSize - kOcbTagSize) {
        return {Code::invalid, "ocb session seal_mosh: packet length overflow"};
    }

    std::uint8_t nonce[kOcbNonceSize] = {};
    make_mosh_nonce(direction_seq, nonce);
    if (has_tx_nonce_ && !nonce_strictly_greater(nonce, last_tx_nonce_.data())) {
        return {Code::nonce_reused, "ocb session seal: transmit nonce must strictly increase"};
    }
    const std::uint64_t msg_blocks = blocks_for_plaintext(pt_len);
    if (msg_blocks > kMaxSessionBlocks || blocks_encrypted_ > kMaxSessionBlocks - msg_blocks) {
        return {Code::limit_exceeded, "ocb session seal: session block limit (2^47) reached"};
    }
    const std::size_t total_len = kMoshWireNonceSize + pt_len + kOcbTagSize;
    const bool alias = (pt != nullptr && pt_len > 0 && !out_packet.empty() &&
                        internal::ranges_overlap(pt, pt_len, out_packet.data(), out_packet.size()));
    if (!alias) {
        out_packet.resize(total_len);
        internal::store_be64(direction_seq, out_packet.data());
        const Status s = seal(nonce, nullptr, 0, pt, pt_len, out_packet.data() + kMoshWireNonceSize,
                              out_packet.data() + kMoshWireNonceSize + pt_len);
        if (!s.ok()) {
            secure_zero(out_packet.data(), out_packet.size());
            return s;
        }
        return {Code::ok, {}};
    }

    std::vector<std::uint8_t> pkt(total_len);
    internal::store_be64(direction_seq, pkt.data());
    const Status s = seal(nonce, nullptr, 0, pt, pt_len, pkt.data() + kMoshWireNonceSize,
                          pkt.data() + kMoshWireNonceSize + pt_len);
    if (!s.ok()) {
        secure_zero(pkt.data(), pkt.size());
        return s;
    }
    out_packet = std::move(pkt);
    return {Code::ok, {}};
}

Status OcbSession::open_mosh(const std::uint8_t* packet, std::size_t packet_len, std::uint64_t& out_direction_seq,
                             std::vector<std::uint8_t>& out_pt) const {
    if (!initialized()) return {Code::invalid, "ocb session open_mosh: session not initialized"};
    if (packet == nullptr) return {Code::invalid, "ocb session open_mosh: null packet"};
    if (packet_len < kMoshWireNonceSize + kOcbTagSize) {
        return {Code::invalid, "ocb session open_mosh: packet shorter than 24-byte header and tag"};
    }

    std::uint8_t nonce[kOcbNonceSize] = {};
    make_mosh_nonce(packet, nonce);
    const std::size_t body_len = packet_len - kMoshWireNonceSize - kOcbTagSize;
    const std::size_t prev_size = out_pt.size();
    const bool alias = (!out_pt.empty() &&
                        internal::ranges_overlap(packet, packet_len, out_pt.data(), out_pt.size()));
    if (!alias && prev_size <= body_len) {
        out_pt.resize(body_len);
        const Status s = open(nonce, nullptr, 0, packet + kMoshWireNonceSize, body_len,
                              packet + kMoshWireNonceSize + body_len, out_pt.data());
        if (!s.ok()) {
            out_pt.resize(prev_size);
            return s;
        }
        out_direction_seq = internal::load_be64(packet);
        return {Code::ok, {}};
    }

    if (body_len <= 16384) {
        std::array<std::uint8_t, 16384> stack_buf{};
        ScrubGuard guard_stack(stack_buf.data(), body_len);
        const Status s = open(nonce, nullptr, 0, packet + kMoshWireNonceSize, body_len,
                              packet + kMoshWireNonceSize + body_len, stack_buf.data());
        if (!s.ok()) return s;
        out_direction_seq = internal::load_be64(packet);
        out_pt.assign(stack_buf.data(), stack_buf.data() + body_len);
        return {Code::ok, {}};
    }

    std::vector<std::uint8_t> plain(body_len);
    ScrubGuard guard_plain(plain.data(), plain.size());
    const Status s = open(nonce, nullptr, 0, packet + kMoshWireNonceSize, body_len,
                          packet + kMoshWireNonceSize + body_len, plain.data());
    if (!s.ok()) return s;
    out_direction_seq = internal::load_be64(packet);
    out_pt.assign(plain.begin(), plain.end());
    return {Code::ok, {}};
}

}  // namespace nexus::core::crypto
