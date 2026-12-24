#include "nexus/vault/crypto.h"
#include "nexus/vault/types.h"

#include "crypto/pq_sign.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#elif defined(__APPLE__) || defined(__FreeBSD__)
#include <stdlib.h>
#else
#include <fcntl.h>
#include <sys/random.h>
#include <unistd.h>
#endif

namespace nexus::app::vault {

void wipe_memory(void* ptr, std::size_t len) noexcept {
    if (!ptr || len == 0) return;
    volatile std::uint8_t* p = static_cast<volatile std::uint8_t*>(ptr);
    for (std::size_t i = 0; i < len; ++i) p[i] = 0;
}

const char* error_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::ok: return "ok";
        case ErrorCode::invalid_argument: return "invalid_argument";
        case ErrorCode::classical_recipient_refused: return "classical_recipient_refused";
        case ErrorCode::mixed_recipients_refused: return "mixed_recipients_refused";
        case ErrorCode::classical_algorithm_refused: return "classical_algorithm_refused";
        case ErrorCode::weak_cipher_refused: return "weak_cipher_refused";
        case ErrorCode::duplicate_seat: return "duplicate_seat";
        case ErrorCode::duplicate_recipient: return "duplicate_recipient";
        case ErrorCode::unknown_seat: return "unknown_seat";
        case ErrorCode::seat_mismatch: return "seat_mismatch";
        case ErrorCode::registry_drift: return "registry_drift";
        case ErrorCode::missing_key: return "missing_key";
        case ErrorCode::tampered_or_corrupt: return "tampered_or_corrupt";
        case ErrorCode::auth_failed: return "auth_failed";
        case ErrorCode::secret_not_found: return "secret_not_found";
        case ErrorCode::exec_denied: return "exec_denied";
        case ErrorCode::owner_scope_denied: return "owner_scope_denied";
        case ErrorCode::held_pending_durability: return "held_pending_durability";
        case ErrorCode::io_error: return "io_error";
        case ErrorCode::lock_busy: return "lock_busy";
        case ErrorCode::compat_unsupported: return "compat_unsupported";
    }
    return "unknown";
}

Status Status::fail(ErrorCode c, std::string msg, std::string s, std::string expected, std::string got,
                    std::string how_to_fix, int err) {
    Status out;
    out.code = c;
    out.os_error = err;
    out.message = std::move(msg);
    out.seat = std::move(s);
    out.expected_recipient = std::move(expected);
    out.got_recipient = std::move(got);
    out.fix = std::move(how_to_fix);
    return out;
}

std::string Status::format() const {
    if (ok()) return "ok";
    std::ostringstream oss;
    oss << error_name(code) << ": " << message;
    if (!seat.empty()) oss << " [seat=" << seat << "]";
    if (!expected_recipient.empty()) oss << " [expected_recipient=" << expected_recipient << "]";
    if (!got_recipient.empty()) oss << " [got_recipient=" << got_recipient << "]";
    if (!fix.empty()) oss << " fix: " << fix;
    if (os_error != 0) {
#if defined(_WIN32)
        char buf[256]{};
        const DWORD n = ::FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                                         static_cast<DWORD>(os_error), 0, buf, static_cast<DWORD>(sizeof(buf)), nullptr);
        std::size_t end = static_cast<std::size_t>(n);
        while (end > 0 && (buf[end - 1] == '\r' || buf[end - 1] == '\n' || buf[end - 1] == ' ' || buf[end - 1] == '.')) {
            --end;
        }
        oss << " (os_error=" << os_error;
        if (end > 0) oss << ": " << std::string_view(buf, end);
        oss << ")";
#else
        oss << " (os_error=" << os_error << ": " << std::strerror(os_error) << ")";
#endif
    }
    return oss.str();
}

std::string owner_name(const Owner& owner) { return owner.empty() ? std::string("unknown") : owner; }

Owner parse_owner(std::string_view text) {
    if (text.empty() || text == "unknown") return Owner{};
    return Owner(text);
}

SecretBytes::SecretBytes(std::size_t size) : data_(size, 0) {}

SecretBytes::SecretBytes(const std::uint8_t* data, std::size_t size) { assign(data, size); }

SecretBytes::SecretBytes(std::vector<std::uint8_t>&& raw) noexcept : data_(std::move(raw)) {}

SecretBytes::SecretBytes(std::string_view utf8) { assign_utf8(utf8); }

SecretBytes::SecretBytes(const SecretBytes& other) : data_(other.data_) {}

SecretBytes& SecretBytes::operator=(const SecretBytes& other) {
    if (this != &other) {
        clear();
        data_ = other.data_;
    }
    return *this;
}

SecretBytes::SecretBytes(SecretBytes&& other) noexcept : data_(std::move(other.data_)) {
    other.clear();
}

SecretBytes& SecretBytes::operator=(SecretBytes&& other) noexcept {
    if (this != &other) {
        clear();
        data_ = std::move(other.data_);
        other.clear();
    }
    return *this;
}

SecretBytes::~SecretBytes() { clear(); }

void SecretBytes::assign(const std::uint8_t* data, std::size_t size) {
    clear();
    if (data && size > 0) data_.assign(data, data + size);
}

void SecretBytes::assign_utf8(std::string_view utf8) {
    clear();
    if (!utf8.empty()) {
        data_.resize(utf8.size());
        std::memcpy(data_.data(), utf8.data(), utf8.size());
    }
}

void SecretBytes::resize(std::size_t new_size) {
    if (new_size < data_.size()) wipe_memory(data_.data() + new_size, data_.size() - new_size);
    if (new_size > data_.capacity() && !data_.empty()) {
        // Grown into a buffer of its own, and the old one wiped before it is freed.
        std::vector<std::uint8_t> grown(new_size, 0);
        std::memcpy(grown.data(), data_.data(), data_.size());
        clear();
        data_ = std::move(grown);
        return;
    }
    data_.resize(new_size, 0);
}

void SecretBytes::clear() noexcept {
    if (!data_.empty()) {
        wipe_memory(data_.data(), data_.size());
        data_.clear();
    }
    if (data_.capacity() > 0) {
        std::vector<std::uint8_t> empty;
        data_.swap(empty);
    }
}

namespace crypto {

bool ct_equal(const void* a, const void* b, std::size_t len) noexcept {
    const auto* pa = static_cast<const std::uint8_t*>(a);
    const auto* pb = static_cast<const std::uint8_t*>(b);
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < len; ++i) diff |= static_cast<std::uint8_t>(pa[i] ^ pb[i]);
    return diff == 0;
}

void ct_select(std::uint8_t* out, const std::uint8_t* when_true, const std::uint8_t* when_false,
               std::size_t len, bool cond) noexcept {
    const std::uint8_t mask = static_cast<std::uint8_t>(-static_cast<int>(cond ? 1 : 0));
    for (std::size_t i = 0; i < len; ++i) {
        out[i] = static_cast<std::uint8_t>((when_true[i] & mask) | (when_false[i] & ~mask));
    }
}

bool random_bytes(void* out, std::size_t len) {
    if (len == 0) return true;
    if (!out) return false;
#if defined(_WIN32)
    auto* dst = static_cast<std::uint8_t*>(out);
    std::size_t off = 0;
    while (off < len) {
        const ULONG chunk = static_cast<ULONG>(std::min<std::size_t>(len - off, 1u << 24));
        if (::BCryptGenRandom(nullptr, static_cast<PUCHAR>(dst + off), chunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
            return false;
        }
        off += static_cast<std::size_t>(chunk);
    }
    return true;
#elif defined(__APPLE__) || defined(__FreeBSD__)
    ::arc4random_buf(out, len);
    return true;
#else
    auto* dst = static_cast<std::uint8_t*>(out);
    std::size_t got = 0;
    while (got < len) {
        const ssize_t n = ::getrandom(dst + got, len - got, 0);
        if (n > 0) {
            got += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == ENOSYS) break;
        return false;
    }
    if (got == len) return true;
    const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    while (got < len) {
        const ssize_t n = ::read(fd, dst + got, len - got);
        if (n > 0) {
            got += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        ::close(fd);
        return false;
    }
    ::close(fd);
    return true;
#endif
}

std::string hex_encode(const void* data, std::size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    const auto* p = static_cast<const std::uint8_t*>(data);
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(p[i] >> 4) & 0xF]);
        out.push_back(kHex[p[i] & 0xF]);
    }
    return out;
}

bool hex_decode(std::string_view hex, std::vector<std::uint8_t>& out) {
    if (hex.size() % 2 != 0) return false;
    auto val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    out.clear();
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        int hi = val(hex[i]);
        int lo = val(hex[i + 1]);
        if (hi < 0 || lo < 0) {
            out.clear();
            return false;
        }
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return true;
}

std::string base64_encode(const void* data, std::size_t len, bool pad) {
    static constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto* p = static_cast<const std::uint8_t*>(data);
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (std::size_t i = 0; i < len; i += 3) {
        const std::uint32_t b0 = p[i];
        const std::uint32_t b1 = (i + 1 < len) ? p[i + 1] : 0;
        const std::uint32_t b2 = (i + 2 < len) ? p[i + 2] : 0;
        const std::uint32_t v = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kB64[(v >> 18) & 63]);
        out.push_back(kB64[(v >> 12) & 63]);
        if (i + 1 < len) out.push_back(kB64[(v >> 6) & 63]);
        else if (pad) out.push_back('=');
        if (i + 2 < len) out.push_back(kB64[v & 63]);
        else if (pad) out.push_back('=');
    }
    return out;
}

bool base64_decode(std::string_view b64, std::vector<std::uint8_t>& out) {
    auto val = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+' || c == '-') return 62;
        if (c == '/' || c == '_') return 63;
        return -1;
    };
    out.clear();
    if (b64.empty()) return true;
    while (!b64.empty() && b64.back() == '=') b64.remove_suffix(1);
    if (b64.size() % 4 == 1) return false;
    out.reserve(b64.size() / 4 * 3 + 3);  // it may be a key: a vector that grew would leave copies in freed memory
    std::uint32_t acc = 0;
    int bits = 0;
    for (unsigned char c : b64) {
        const int v = val(c);
        if (v < 0) {
            wipe_memory(out.data(), out.size());
            out.clear();
            return false;
        }
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((acc >> bits) & 0xFF));
        }
    }
    if (bits > 0 && ((acc & ((1u << bits) - 1u)) != 0)) {
        wipe_memory(out.data(), out.size());
        out.clear();
        return false;
    }
    return true;
}

namespace {

constexpr std::uint32_t kBech32Const = 1u;
constexpr std::uint32_t kBech32mConst = 0x2bc830a3u;
constexpr char kBech32Charset[] = "qpzry9x8gf2tvdw0s3jn54khce6mua7l";

std::uint32_t bech32_polymod(const std::vector<std::uint8_t>& values) {
    static constexpr std::uint32_t gen[5] = {0x3b6a57b2u, 0x26508e6du, 0x1ea119fau, 0x3d4233ddu, 0x2a1462b3u};
    std::uint32_t chk = 1;
    for (std::uint8_t v : values) {
        const std::uint8_t top = static_cast<std::uint8_t>(chk >> 25);
        chk = ((chk & 0x1ffffffu) << 5) ^ v;
        for (int i = 0; i < 5; ++i) {
            if ((top >> i) & 1u) chk ^= gen[i];
        }
    }
    return chk;
}

std::vector<std::uint8_t> bech32_hrp_expand(std::string_view hrp) {
    std::vector<std::uint8_t> out;
    out.reserve(hrp.size() * 2 + 1);
    for (unsigned char c : hrp) out.push_back(c >> 5);
    out.push_back(0);
    for (unsigned char c : hrp) out.push_back(c & 31);
    return out;
}

bool convert_bits(const std::uint8_t* in, std::size_t len, int frombits, int tobits, bool pad,
                  std::vector<std::uint8_t>& out) {
    std::uint32_t acc = 0;
    int bits = 0;
    const std::uint32_t maxv = (1u << tobits) - 1u;
    for (std::size_t i = 0; i < len; ++i) {
        const std::uint32_t v = in[i];
        if ((v >> frombits) != 0) return false;
        acc = (acc << frombits) | v;
        bits += frombits;
        while (bits >= tobits) {
            bits -= tobits;
            out.push_back(static_cast<std::uint8_t>((acc >> bits) & maxv));
        }
    }
    if (pad) {
        if (bits > 0) out.push_back(static_cast<std::uint8_t>((acc << (tobits - bits)) & maxv));
    } else if (bits >= frombits || ((acc << (tobits - bits)) & maxv) != 0) {
        return false;
    }
    return true;
}

} // namespace

std::string bech32_encode(std::string_view hrp, const std::uint8_t* data, std::size_t len, bool bech32m) {
    std::vector<std::uint8_t> five;
    five.reserve((len * 8 + 4) / 5);
    convert_bits(data, len, 8, 5, true, five);
    std::vector<std::uint8_t> values = bech32_hrp_expand(hrp);
    values.insert(values.end(), five.begin(), five.end());
    values.resize(values.size() + 6, 0);
    const std::uint32_t target = bech32m ? kBech32mConst : kBech32Const;
    const std::uint32_t polymod = bech32_polymod(values) ^ target;
    std::string out(hrp);
    out.push_back('1');
    for (std::uint8_t v : five) out.push_back(kBech32Charset[v]);
    for (int i = 0; i < 6; ++i) out.push_back(kBech32Charset[(polymod >> (5 * (5 - i))) & 31]);
    return out;
}

bool bech32_decode(std::string_view encoded, Bech32Decoded& out) {
    if (encoded.size() < 8) return false;
    bool has_lower = false, has_upper = false;
    std::size_t sep = std::string_view::npos;
    for (std::size_t i = 0; i < encoded.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(encoded[i]);
        if (c < 33 || c > 126) return false;
        if (c >= 'a' && c <= 'z') has_lower = true;
        if (c >= 'A' && c <= 'Z') has_upper = true;
        if (c == '1') sep = i;
    }
    if (has_lower && has_upper) return false;
    if (sep == std::string_view::npos || sep == 0 || sep + 7 > encoded.size()) return false;
    out.hrp.assign(encoded.substr(0, sep));
    for (char& ch : out.hrp) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    // What is decoded may be a private key: every copy of its digits is wiped, however this returns, and no vector that
    // holds them grows.
    struct Wiped {
        std::vector<std::uint8_t> v;
        ~Wiped() { wipe_memory(v.data(), v.size()); }
    } digits, checked;
    std::vector<std::uint8_t>& vals = digits.v;
    vals.reserve(encoded.size() - sep - 1);
    for (std::size_t i = sep + 1; i < encoded.size(); ++i) {
        char c = encoded[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        const char* p = std::strchr(kBech32Charset, c);
        if (!p) return false;
        vals.push_back(static_cast<std::uint8_t>(p - kBech32Charset));
    }
    const std::vector<std::uint8_t> hrp_part = bech32_hrp_expand(out.hrp);
    std::vector<std::uint8_t>& chk_in = checked.v;
    chk_in.reserve(hrp_part.size() + vals.size());
    chk_in.insert(chk_in.end(), hrp_part.begin(), hrp_part.end());
    chk_in.insert(chk_in.end(), vals.begin(), vals.end());
    const std::uint32_t res = bech32_polymod(chk_in);
    if (res != kBech32Const && res != kBech32mConst) return false;
    out.is_bech32m = (res == kBech32mConst);
    out.data.clear();
    out.data.reserve(vals.size());
    return convert_bits(vals.data(), vals.size() - 6, 5, 8, false, out.data);
}

namespace {

namespace core_crypto = ::nexus::core::crypto;

// core/crypto answers in a vector; the bytes may be key material, so they are copied out and wiped before it frees.
// An answer of another length is core refusing a null pointer with a length: a programming error, never a digest.
template <std::size_t N>
std::array<std::uint8_t, N> take_digest(core_crypto::Bytes&& d) {
    if (d.size() != N) std::abort();
    std::array<std::uint8_t, N> out{};
    std::memcpy(out.data(), d.data(), N);
    wipe_memory(d.data(), d.size());
    return out;
}

const std::uint8_t* bytes_of(const void* data, std::size_t len) {
    static constexpr std::uint8_t kEmpty = 0;
    return len > 0 ? static_cast<const std::uint8_t*>(data) : &kEmpty;
}

} // namespace

// The hashes are core/crypto's, the one copy in nexus (SHA-2, and SHA-3 and SHAKE from PQClean's FIPS 202); the vault
// keeps no implementation of its own (app/cmake/check_no_own_crypto.cmake). HMAC and HKDF are built on them here.
std::array<std::uint8_t, 32> sha256(const void* data, std::size_t len) {
    return take_digest<32>(core_crypto::sha256(bytes_of(data, len), len));
}

std::array<std::uint8_t, 64> sha512(const void* data, std::size_t len) {
    return take_digest<64>(core_crypto::sha512(bytes_of(data, len), len));
}

std::array<std::uint8_t, 32> hmac_sha256(const void* key, std::size_t key_len, const void* data, std::size_t len) {
    std::array<std::uint8_t, 64> k_pad{};
    if (key_len > 64) {
        auto kh = sha256(key, key_len);
        std::memcpy(k_pad.data(), kh.data(), 32);
    } else if (key_len > 0 && key) {
        std::memcpy(k_pad.data(), key, key_len);
    }
    std::array<std::uint8_t, 64> ipad{}, opad{};
    for (std::size_t i = 0; i < 64; ++i) {
        ipad[i] = static_cast<std::uint8_t>(k_pad[i] ^ 0x36u);
        opad[i] = static_cast<std::uint8_t>(k_pad[i] ^ 0x5cu);
    }
    std::vector<std::uint8_t> inner_msg(64 + len);
    std::memcpy(inner_msg.data(), ipad.data(), 64);
    if (len > 0 && data) std::memcpy(inner_msg.data() + 64, data, len);
    auto inner_hash = sha256(inner_msg.data(), inner_msg.size());
    wipe_memory(inner_msg.data(), inner_msg.size());

    std::array<std::uint8_t, 96> outer_msg{};
    std::memcpy(outer_msg.data(), opad.data(), 64);
    std::memcpy(outer_msg.data() + 64, inner_hash.data(), 32);
    auto res = sha256(outer_msg.data(), outer_msg.size());
    wipe_memory(outer_msg.data(), outer_msg.size());
    wipe_memory(k_pad.data(), k_pad.size());
    wipe_memory(ipad.data(), ipad.size());
    wipe_memory(opad.data(), opad.size());
    wipe_memory(inner_hash.data(), inner_hash.size());
    return res;
}

bool hkdf_sha256(const void* salt, std::size_t salt_len, const void* ikm, std::size_t ikm_len,
                 const void* info, std::size_t info_len, std::uint8_t* out, std::size_t out_len) {
    if (out_len > 255 * 32 || (out_len > 0 && !out)) return false;
    std::array<std::uint8_t, 32> zero_salt{};
    const void* actual_salt = (salt && salt_len > 0) ? salt : zero_salt.data();
    const std::size_t actual_salt_len = (salt && salt_len > 0) ? salt_len : 32;
    auto prk = hmac_sha256(actual_salt, actual_salt_len, ikm, ikm_len);

    std::array<std::uint8_t, 32> t{};
    std::size_t t_len = 0;
    std::size_t pos = 0;
    std::uint8_t counter = 1;
    std::vector<std::uint8_t> msg;
    msg.reserve(32 + info_len + 1);
    while (pos < out_len) {
        msg.clear();
        msg.insert(msg.end(), t.data(), t.data() + t_len);
        if (info && info_len > 0) {
            const auto* pi = static_cast<const std::uint8_t*>(info);
            msg.insert(msg.end(), pi, pi + info_len);
        }
        msg.push_back(counter++);
        t = hmac_sha256(prk.data(), prk.size(), msg.data(), msg.size());
        t_len = 32;
        const std::size_t take = std::min<std::size_t>(32, out_len - pos);
        std::memcpy(out + pos, t.data(), take);
        pos += take;
    }
    wipe_memory(prk.data(), prk.size());
    wipe_memory(t.data(), t.size());
    wipe_memory(msg.data(), msg.size());
    return true;
}

// SHAKE128 (rate 168) or SHAKE256 (rate 136), the only sponges the vault uses: anything else is a programming error.
ShakeState::ShakeState(std::size_t rate_bytes, std::uint8_t domain_pad) {
    if (domain_pad != 0x1F || (rate_bytes != 168 && rate_bytes != 136)) std::abort();
    impl_ = std::make_unique<core_crypto::Shake>(rate_bytes == 168 ? core_crypto::Shake::Kind::Shake128
                                                                   : core_crypto::Shake::Kind::Shake256);
}

ShakeState::~ShakeState() = default;

void ShakeState::absorb(const void* data, std::size_t len) {
    if (!data || len == 0) return;
    impl_->absorb(static_cast<const std::uint8_t*>(data), len);
}

void ShakeState::finalize() { impl_->squeeze(nullptr, 0); }

void ShakeState::squeeze(std::uint8_t* out, std::size_t len) { impl_->squeeze(out, len); }

std::array<std::uint8_t, 32> sha3_256(const void* data, std::size_t len) {
    return take_digest<32>(core_crypto::sha3_256(bytes_of(data, len), len));
}

std::array<std::uint8_t, 64> sha3_512(const void* data, std::size_t len) {
    return take_digest<64>(core_crypto::sha3_512(bytes_of(data, len), len));
}

void shake128(const void* in, std::size_t in_len, std::uint8_t* out, std::size_t out_len) {
    ShakeState s(168, 0x1F);
    s.absorb(in, in_len);
    s.squeeze(out, out_len);
}

void shake256(const void* in, std::size_t in_len, std::uint8_t* out, std::size_t out_len) {
    ShakeState s(136, 0x1F);
    s.absorb(in, in_len);
    s.squeeze(out, out_len);
}

} // namespace crypto
} // namespace nexus::app::vault
