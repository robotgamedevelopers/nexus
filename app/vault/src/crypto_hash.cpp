#include "nexus/vault/crypto.h"
#include "nexus/vault/types.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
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

const char* owner_name(Owner owner) noexcept {
    switch (owner) {
        case Owner::glenn: return "glenn";
        case Owner::patrick: return "patrick";
        case Owner::unknown: return "unknown";
    }
    return "unknown";
}

Owner parse_owner(std::string_view text) noexcept {
    if (text == "glenn") return Owner::glenn;
    if (text == "patrick") return Owner::patrick;
    return Owner::unknown;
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
    if (new_size > data_.capacity()) {
        // Growing past capacity reallocates: copy into the new buffer here and wipe the old one before it is freed,
        // rather than let the vector free the old bytes as they are.
        std::vector<std::uint8_t> grown;
        grown.reserve(new_size);
        grown.assign(data_.begin(), data_.end());
        grown.resize(new_size, 0);
        wipe_memory(data_.data(), data_.size());
        data_.swap(grown);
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
    // The decoded bytes may be a key: reserve their whole length first so push_back never reallocates (a
    // reallocation frees the bytes decoded so far unwiped), and wipe whatever a refusal leaves behind.
    auto refuse = [&out]() {
        if (!out.empty()) wipe_memory(out.data(), out.size());
        out.clear();
        return false;
    };
    if (!out.empty()) wipe_memory(out.data(), out.size());
    out.clear();
    if (b64.empty()) return true;
    while (!b64.empty() && b64.back() == '=') b64.remove_suffix(1);
    if (b64.size() % 4 == 1) return false;
    if (out.capacity() < (b64.size() * 3) / 4 + 1) {
        std::vector<std::uint8_t> fresh;
        out.swap(fresh);
        out.reserve((b64.size() * 3) / 4 + 1);
    }
    std::uint32_t acc = 0;
    int bits = 0;
    for (unsigned char c : b64) {
        const int v = val(c);
        if (v < 0) return refuse();
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((acc >> bits) & 0xFF));
        }
    }
    if (bits > 0 && ((acc & ((1u << bits) - 1u)) != 0)) return refuse();
    acc = 0;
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
    std::vector<std::uint8_t> vals;
    vals.reserve(encoded.size() - sep - 1);
    for (std::size_t i = sep + 1; i < encoded.size(); ++i) {
        char c = encoded[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        const char* p = std::strchr(kBech32Charset, c);
        if (!p) return false;
        vals.push_back(static_cast<std::uint8_t>(p - kBech32Charset));
    }
    std::vector<std::uint8_t> chk_in = bech32_hrp_expand(out.hrp);
    chk_in.insert(chk_in.end(), vals.begin(), vals.end());
    const std::uint32_t res = bech32_polymod(chk_in);
    if (res != kBech32Const && res != kBech32mConst) return false;
    out.is_bech32m = (res == kBech32mConst);
    out.data.clear();
    return convert_bits(vals.data(), vals.size() - 6, 5, 8, false, out.data);
}

namespace {

inline std::uint32_t rotr32(std::uint32_t x, int n) { return n == 0 ? x : ((x >> n) | (x << (32 - n))); }
inline std::uint64_t rotr64(std::uint64_t x, int n) { return n == 0 ? x : ((x >> n) | (x << (64 - n))); }
inline std::uint64_t rotl64(std::uint64_t x, int n) { return n == 0 ? x : ((x << n) | (x >> (64 - n))); }

constexpr std::uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

struct Sha256Ctx {
    std::uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                          0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    std::uint8_t buf[64]{};
    std::size_t used = 0;
    std::uint64_t total = 0;

    void block(const std::uint8_t* p) {
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (std::uint32_t(p[4 * i]) << 24) | (std::uint32_t(p[4 * i + 1]) << 16) |
                   (std::uint32_t(p[4 * i + 2]) << 8) | std::uint32_t(p[4 * i + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t t1 = hh + S1 + ch + kSha256K[i] + w[i];
            const std::uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = S0 + maj;
            hh = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    void update(const void* data, std::size_t len) {
        if (!data || len == 0) return;
        const auto* p = static_cast<const std::uint8_t*>(data);
        total += len;
        if (used > 0) {
            const std::size_t take = std::min(len, 64 - used);
            std::memcpy(buf + used, p, take);
            used += take; p += take; len -= take;
            if (used == 64) { block(buf); used = 0; }
        }
        while (len >= 64) { block(p); p += 64; len -= 64; }
        if (len > 0) { std::memcpy(buf, p, len); used = len; }
    }

    std::array<std::uint8_t, 32> finish() {
        const std::uint64_t bits = total * 8;
        buf[used++] = 0x80;
        if (used > 56) {
            while (used < 64) buf[used++] = 0;
            block(buf);
            used = 0;
        }
        while (used < 56) buf[used++] = 0;
        for (int i = 0; i < 8; ++i) buf[56 + i] = static_cast<std::uint8_t>(bits >> (56 - 8 * i));
        block(buf);
        std::array<std::uint8_t, 32> out{};
        for (int i = 0; i < 8; ++i) {
            out[4 * i] = static_cast<std::uint8_t>(h[i] >> 24);
            out[4 * i + 1] = static_cast<std::uint8_t>(h[i] >> 16);
            out[4 * i + 2] = static_cast<std::uint8_t>(h[i] >> 8);
            out[4 * i + 3] = static_cast<std::uint8_t>(h[i]);
        }
        wipe_memory(this, sizeof(*this));
        return out;
    }
};

constexpr std::uint64_t kSha512K[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

struct Sha512Ctx {
    std::uint64_t h[8] = {0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL,
                          0xa54ff53a5f1d36f1ULL, 0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
                          0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL};
    std::uint8_t buf[128]{};
    std::size_t used = 0;
    std::uint64_t total_lo = 0;
    std::uint64_t total_hi = 0;

    void block(const std::uint8_t* p) {
        std::uint64_t w[80];
        for (int i = 0; i < 16; ++i) {
            std::uint64_t v = 0;
            for (int b = 0; b < 8; ++b) v = (v << 8) | p[8 * i + b];
            w[i] = v;
        }
        for (int i = 16; i < 80; ++i) {
            const std::uint64_t s0 = rotr64(w[i - 15], 1) ^ rotr64(w[i - 15], 8) ^ (w[i - 15] >> 7);
            const std::uint64_t s1 = rotr64(w[i - 2], 19) ^ rotr64(w[i - 2], 61) ^ (w[i - 2] >> 6);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint64_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 80; ++i) {
            const std::uint64_t S1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
            const std::uint64_t ch = (e & f) ^ ((~e) & g);
            const std::uint64_t t1 = hh + S1 + ch + kSha512K[i] + w[i];
            const std::uint64_t S0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
            const std::uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint64_t t2 = S0 + maj;
            hh = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    void update(const void* data, std::size_t len) {
        if (!data || len == 0) return;
        const auto* p = static_cast<const std::uint8_t*>(data);
        const std::uint64_t prev = total_lo;
        total_lo += len;
        if (total_lo < prev) ++total_hi;
        if (used > 0) {
            const std::size_t take = std::min(len, 128 - used);
            std::memcpy(buf + used, p, take);
            used += take; p += take; len -= take;
            if (used == 128) { block(buf); used = 0; }
        }
        while (len >= 128) { block(p); p += 128; len -= 128; }
        if (len > 0) { std::memcpy(buf, p, len); used = len; }
    }

    std::array<std::uint8_t, 64> finish() {
        const std::uint64_t bits_hi = (total_hi << 3) | (total_lo >> 61);
        const std::uint64_t bits_lo = total_lo << 3;
        buf[used++] = 0x80;
        if (used > 112) {
            while (used < 128) buf[used++] = 0;
            block(buf);
            used = 0;
        }
        while (used < 112) buf[used++] = 0;
        for (int i = 0; i < 8; ++i) buf[112 + i] = static_cast<std::uint8_t>(bits_hi >> (56 - 8 * i));
        for (int i = 0; i < 8; ++i) buf[120 + i] = static_cast<std::uint8_t>(bits_lo >> (56 - 8 * i));
        block(buf);
        std::array<std::uint8_t, 64> out{};
        for (int i = 0; i < 8; ++i) {
            for (int b = 0; b < 8; ++b) out[8 * i + b] = static_cast<std::uint8_t>(h[i] >> (56 - 8 * b));
        }
        wipe_memory(this, sizeof(*this));
        return out;
    }
};

constexpr std::uint64_t kKeccakRc[24] = {
    0x0000000000000001ULL, 0x0000000000008082ULL, 0x800000000000808aULL, 0x8000000080008000ULL,
    0x000000000000808bULL, 0x0000000080000001ULL, 0x8000000080008081ULL, 0x8000000000008009ULL,
    0x000000000000008aULL, 0x0000000000000088ULL, 0x0000000080008009ULL, 0x000000008000000aULL,
    0x000000008000808bULL, 0x800000000000008bULL, 0x8000000000008089ULL, 0x8000000000008003ULL,
    0x8000000000008002ULL, 0x8000000000000080ULL, 0x000000000000800aULL, 0x800000008000000aULL,
    0x8000000080008081ULL, 0x8000000000008080ULL, 0x0000000080000001ULL, 0x8000000080008008ULL,
};

constexpr int kKeccakRho[25] = {
    0, 1, 62, 28, 27, 36, 44, 6, 55, 20, 3, 10, 43, 25, 39, 41, 45, 15, 21, 8, 18, 2, 61, 56, 14,
};

void keccak_f1600(std::array<std::uint64_t, 25>& st) {
    for (int round = 0; round < 24; ++round) {
        std::uint64_t c[5]{};
        for (int x = 0; x < 5; ++x) c[x] = st[x] ^ st[x + 5] ^ st[x + 10] ^ st[x + 15] ^ st[x + 20];
        std::uint64_t d[5]{};
        for (int x = 0; x < 5; ++x) d[x] = c[(x + 4) % 5] ^ rotl64(c[(x + 1) % 5], 1);
        for (int i = 0; i < 25; ++i) st[i] ^= d[i % 5];

        std::uint64_t b[25]{};
        for (int y = 0; y < 5; ++y) {
            for (int x = 0; x < 5; ++x) {
                const int idx = x + 5 * y;
                const int nx = y;
                const int ny = (2 * x + 3 * y) % 5;
                b[nx + 5 * ny] = rotl64(st[idx], kKeccakRho[idx]);
            }
        }
        for (int y = 0; y < 5; ++y) {
            for (int x = 0; x < 5; ++x) {
                st[x + 5 * y] = b[x + 5 * y] ^ ((~b[(x + 1) % 5 + 5 * y]) & b[(x + 2) % 5 + 5 * y]);
            }
        }
        st[0] ^= kKeccakRc[round];
    }
}

void absorb_block_xor(std::array<std::uint64_t, 25>& st, const std::uint8_t* blk, std::size_t rate) {
    for (std::size_t i = 0; i < rate / 8; ++i) {
        std::uint64_t lane = 0;
        for (int b = 0; b < 8; ++b) lane |= static_cast<std::uint64_t>(blk[8 * i + b]) << (8 * b);
        st[i] ^= lane;
    }
}

} // namespace

std::array<std::uint8_t, 32> sha256(const void* data, std::size_t len) {
    Sha256Ctx ctx;
    ctx.update(data, len);
    return ctx.finish();
}

std::array<std::uint8_t, 64> sha512(const void* data, std::size_t len) {
    Sha512Ctx ctx;
    ctx.update(data, len);
    return ctx.finish();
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
    Sha256Ctx inner;
    inner.update(ipad.data(), 64);
    inner.update(data, len);
    auto inner_hash = inner.finish();

    Sha256Ctx outer;
    outer.update(opad.data(), 64);
    outer.update(inner_hash.data(), inner_hash.size());
    auto res = outer.finish();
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

ShakeState::ShakeState(std::size_t rate_bytes, std::uint8_t domain_pad) : rate_(rate_bytes), pad_(domain_pad) {}

ShakeState::~ShakeState() { wipe_memory(this, sizeof(*this)); }

void ShakeState::absorb(const void* data, std::size_t len) {
    if (finalized_ || !data || len == 0) return;
    const auto* p = static_cast<const std::uint8_t*>(data);
    if (pos_ > 0) {
        const std::size_t take = std::min(len, rate_ - pos_);
        std::memcpy(buf_.data() + pos_, p, take);
        pos_ += take; p += take; len -= take;
        if (pos_ == rate_) {
            absorb_block_xor(st_, buf_.data(), rate_);
            keccak_f1600(st_);
            pos_ = 0;
        }
    }
    while (len >= rate_) {
        absorb_block_xor(st_, p, rate_);
        keccak_f1600(st_);
        p += rate_;
        len -= rate_;
    }
    if (len > 0) {
        std::memcpy(buf_.data(), p, len);
        pos_ = len;
    }
}

void ShakeState::finalize() {
    if (finalized_) return;
    std::memset(buf_.data() + pos_, 0, rate_ - pos_);
    buf_[pos_] ^= pad_;
    buf_[rate_ - 1] ^= 0x80u;
    absorb_block_xor(st_, buf_.data(), rate_);
    keccak_f1600(st_);
    pos_ = 0;
    finalized_ = true;
}

void ShakeState::squeeze(std::uint8_t* out, std::size_t len) {
    if (!finalized_) finalize();
    std::size_t off = 0;
    while (off < len) {
        if (pos_ == rate_) {
            keccak_f1600(st_);
            pos_ = 0;
        }
        const std::size_t lane = pos_ / 8;
        const int shift = static_cast<int>((pos_ % 8) * 8);
        out[off++] = static_cast<std::uint8_t>(st_[lane] >> shift);
        ++pos_;
    }
}

std::array<std::uint8_t, 32> sha3_256(const void* data, std::size_t len) {
    ShakeState s(136, 0x06);
    s.absorb(data, len);
    std::array<std::uint8_t, 32> out{};
    s.squeeze(out.data(), out.size());
    return out;
}

std::array<std::uint8_t, 64> sha3_512(const void* data, std::size_t len) {
    ShakeState s(72, 0x06);
    s.absorb(data, len);
    std::array<std::uint8_t, 64> out{};
    s.squeeze(out.data(), out.size());
    return out;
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
