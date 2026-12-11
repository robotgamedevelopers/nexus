// nexus core, layer 4 crypto: constant-time AES block cipher and RFC 7253 AES-OCB3 over vendored BearSSL aes_ct64.
// Supports AES-128-OCB (mosh 1.4.0 wire compatibility) and AES-256-OCB (post-quantum link), 16-byte tags, and
// 12-byte nonces (plus general RFC 7253 1..15-byte nonces). Plain C++17, zero compiler extensions, zero intrinsics,
// zero OS or external crypto library dependencies.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nexus::core::crypto {

inline constexpr std::size_t kAesBlockSize = 16, kAes128KeySize = 16, kAes256KeySize = 32;
inline constexpr std::size_t kCnsa2MinSymmetricKeySize = kAes256KeySize;
inline constexpr std::size_t kCnsa2MinHashBytes = 48;  // SHA-384 minimum (SHA-512 is 64 bytes).
inline constexpr bool is_cnsa2_symmetric_key_size(std::size_t key_len) noexcept {
    return key_len == kAes256KeySize;
}
inline constexpr std::size_t kOcbTagSize = 16, kOcbNonceSize = 12, kOcbMinNonceSize = 1, kOcbMaxNonceSize = 15, kMoshWireNonceSize = 8;
inline constexpr std::uint64_t kMaxSessionBlocks = std::uint64_t{1} << 47;

enum class Code { ok, invalid, auth_failed, nonce_reused, limit_exceeded };
struct [[nodiscard]] Status { Code code = Code::ok; std::string what; bool ok() const noexcept { return code == Code::ok; } };

const char* code_name(Code code) noexcept;

// Explicitly zeroes `size` bytes at `data` so dead-store elimination cannot remove the wipe.
void secure_zero(void* data, std::size_t size) noexcept;

// Constant-time equality comparison of `size` bytes at `a` and `b`.
bool constant_time_equal(const void* a, const void* b, std::size_t size) noexcept;

// Converts Mosh's 64-bit wire direction/sequence nonce into RFC 7253's 12-byte OCB nonce:
// bytes [0..3] = 0x00, bytes [4..11] = big-endian `direction_seq`.
void make_mosh_nonce(std::uint64_t direction_seq, std::uint8_t out_nonce[kOcbNonceSize]) noexcept;
void make_mosh_nonce(const std::uint8_t wire_nonce[kMoshWireNonceSize], std::uint8_t out_nonce[kOcbNonceSize]) noexcept;
std::uint64_t mosh_nonce_value(const std::uint8_t nonce[kOcbNonceSize]) noexcept;

// Constant-time AES-128 / AES-256 block cipher backed by BearSSL aes_ct64 (bitsliced, zero tables, zero
// secret-dependent branches). Key material is explicitly zeroed on clear(), move-out, and destruction.
class AesBlockCipher {
public: AesBlockCipher() noexcept = default;
    AesBlockCipher(AesBlockCipher&& other) noexcept; AesBlockCipher& operator=(AesBlockCipher&& other) noexcept;
    AesBlockCipher(const AesBlockCipher&) = delete; AesBlockCipher& operator=(const AesBlockCipher&) = delete;
    ~AesBlockCipher();

    // `key_len` must be kAes128KeySize (16) or kAes256KeySize (32). On refusal, leaves prior state untouched.
    Status init(const std::uint8_t* key, std::size_t key_len);
    void clear() noexcept;

    bool initialized() const noexcept { return initialized_; }
    std::size_t key_size() const noexcept { return key_size_; }

    // Encrypts or decrypts `num_blocks` 16-byte blocks in 4-block bitslice batches. `in` and `out` may be
    // disjoint or identical (`in == out`); partial overlap is refused.
    Status encrypt_blocks(const std::uint8_t* in, std::uint8_t* out, std::size_t num_blocks) const;
    Status decrypt_blocks(const std::uint8_t* in, std::uint8_t* out, std::size_t num_blocks) const;

    Status encrypt_block(const std::uint8_t in[kAesBlockSize], std::uint8_t out[kAesBlockSize]) const;
    Status decrypt_block(const std::uint8_t in[kAesBlockSize], std::uint8_t out[kAesBlockSize]) const;

private: Status transform_blocks(const std::uint8_t* in, std::uint8_t* out, std::size_t num_blocks, bool encrypt) const;

    std::array<std::uint64_t, 120> sk_exp_{}; unsigned num_rounds_ = 0; std::size_t key_size_ = 0; bool initialized_ = false;
};

// Stateless (per-call nonce), constant-time RFC 7253 AES-OCB3 with 16-byte authentication tag.
// Supports AES-128-OCB (16-byte key) and AES-256-OCB (32-byte key). seal() and open() do not mutate *this and
// are safe to call concurrently across threads once initialized.
class AesOcb {
public: AesOcb() noexcept = default;
    AesOcb(AesOcb&& other) noexcept; AesOcb& operator=(AesOcb&& other) noexcept;
    AesOcb(const AesOcb&) = delete; AesOcb& operator=(const AesOcb&) = delete;
    ~AesOcb();
    Status init(const std::uint8_t* key, std::size_t key_len);
    // CNSA 2.0 / post-quantum initialization: requires a 256-bit (32-byte) key; refuses AES-128.
    Status init_pq(const std::uint8_t* key, std::size_t key_len);
    void clear() noexcept;

    bool initialized() const noexcept { return cipher_.initialized(); }
    std::size_t key_size() const noexcept { return cipher_.key_size(); }

    // Detached tag API (general RFC 7253 nonce length 1..15 bytes, or 12-byte convenience overload).
    // `pt` and `ct` may be disjoint or identical (`ct == pt`); partial overlap is refused.
    // On open() failure (including auth_failed), zero bytes are written to `pt`.
    Status seal(const std::uint8_t* nonce, std::size_t nonce_len, const std::uint8_t* ad, std::size_t ad_len,
                const std::uint8_t* pt, std::size_t pt_len, std::uint8_t* ct, std::uint8_t out_tag[kOcbTagSize]) const;
    Status seal(const std::uint8_t nonce[kOcbNonceSize], const std::uint8_t* ad, std::size_t ad_len,
                const std::uint8_t* pt, std::size_t pt_len, std::uint8_t* ct, std::uint8_t out_tag[kOcbTagSize]) const;

    Status open(const std::uint8_t* nonce, std::size_t nonce_len, const std::uint8_t* ad, std::size_t ad_len,
                const std::uint8_t* ct, std::size_t ct_len, const std::uint8_t tag[kOcbTagSize], std::uint8_t* pt) const;
    Status open(const std::uint8_t nonce[kOcbNonceSize], const std::uint8_t* ad, std::size_t ad_len,
                const std::uint8_t* ct, std::size_t ct_len, const std::uint8_t tag[kOcbTagSize], std::uint8_t* pt) const;

    // Bundled `ciphertext || 16-byte tag` API (as used on Mosh's wire body).
    // `out_ct_and_tag` must have room for `pt_len + kOcbTagSize` bytes (and may equal `pt` for in-place).
    // `total_len` in open_bundled must be at least kOcbTagSize. On failure, zero bytes are written to `pt`.
    Status seal_bundled(const std::uint8_t* nonce, std::size_t nonce_len, const std::uint8_t* ad, std::size_t ad_len,
                        const std::uint8_t* pt, std::size_t pt_len, std::uint8_t* out_ct_and_tag) const;
    Status open_bundled(const std::uint8_t* nonce, std::size_t nonce_len, const std::uint8_t* ad, std::size_t ad_len,
                        const std::uint8_t* ct_and_tag, std::size_t total_len, std::uint8_t* pt,
                        std::size_t* out_pt_len = nullptr) const;

    struct Block { std::uint64_t hi = 0, lo = 0; };

private: static constexpr std::size_t kLTableSize = 32;

    Block get_l(std::size_t tz) const noexcept;
    Status initial_offset(const std::uint8_t* nonce, std::size_t nonce_len, Block& out) const;
    Status hash_ad(const std::uint8_t* ad, std::size_t ad_len, Block& out) const;
    Status process_partial(const std::uint8_t* in_tail, std::size_t rem, bool encrypt, Block& offset,
                           Block& checksum, std::uint8_t* out_tail) const;
    Status compute_tag(const Block& checksum, const Block& offset, const Block& ad_hash, std::uint8_t out_tag[kOcbTagSize]) const;
    Status crypt(bool encrypt, const std::uint8_t* nonce, std::size_t nonce_len, const std::uint8_t* ad,
                 std::size_t ad_len, const std::uint8_t* in, std::size_t len, const std::uint8_t* in_tag,
                 std::uint8_t* out, std::uint8_t* out_tag) const;

    AesBlockCipher cipher_; Block l_star_{}, l_dollar_{}; std::array<Block, kLTableSize> l_table_{};
};

// Stateful AEAD session wrapper: enforces strictly increasing 12-byte big-endian transmit nonces (preventing
// nonce reuse in O(1) state) and the 2^47-block per-key birthday bound, and provides Mosh wire packet framing
// (`8-byte BE direction_seq || ciphertext || 16-byte tag`).
class OcbSession {
public: OcbSession() noexcept = default;
    OcbSession(OcbSession&& other) noexcept; OcbSession& operator=(OcbSession&& other) noexcept;
    OcbSession(const OcbSession&) = delete; OcbSession& operator=(const OcbSession&) = delete;
    ~OcbSession();
    Status init(const std::uint8_t* key, std::size_t key_len);
    // CNSA 2.0 / post-quantum initialization: requires a 256-bit (32-byte) key; refuses AES-128.
    Status init_pq(const std::uint8_t* key, std::size_t key_len);
    void clear() noexcept;

    bool initialized() const noexcept { return ocb_.initialized(); }
    std::size_t key_size() const noexcept { return ocb_.key_size(); }
    std::uint64_t blocks_encrypted() const noexcept { return blocks_encrypted_; }

    Status seal(const std::uint8_t nonce[kOcbNonceSize], const std::uint8_t* ad, std::size_t ad_len,
                const std::uint8_t* pt, std::size_t pt_len, std::uint8_t* ct, std::uint8_t out_tag[kOcbTagSize]);
    Status open(const std::uint8_t nonce[kOcbNonceSize], const std::uint8_t* ad, std::size_t ad_len,
                const std::uint8_t* ct, std::size_t ct_len, const std::uint8_t tag[kOcbTagSize], std::uint8_t* pt) const;

    Status seal_mosh(std::uint64_t direction_seq, const std::uint8_t* pt, std::size_t pt_len, std::vector<std::uint8_t>& out_packet);
    Status open_mosh(const std::uint8_t* packet, std::size_t packet_len, std::uint64_t& out_direction_seq,
                     std::vector<std::uint8_t>& out_pt) const;

    // Test only: sets the encrypted block counter directly to exercise the kMaxSessionBlocks refusal boundary.
    void set_blocks_encrypted_for_test(std::uint64_t blocks) noexcept { blocks_encrypted_ = blocks; }

private: Status validate_seal(const std::uint8_t nonce[kOcbNonceSize], std::size_t pt_len, std::uint64_t& msg_blocks) const;
    AesOcb ocb_;
    std::array<std::uint8_t, kOcbNonceSize> last_tx_nonce_{};
    bool has_tx_nonce_ = false;
    std::uint64_t blocks_encrypted_ = 0;
};

}  // namespace nexus::core::crypto
