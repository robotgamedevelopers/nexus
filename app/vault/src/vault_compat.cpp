#include "nexus/vault/compat.h"
#include "nexus/vault/crypto.h"
#include "nexus/vault/fs.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <sstream>

namespace nexus::app::vault::compat {
namespace {

std::string_view trim_sv(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

std::string strip_ws(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') out.push_back(static_cast<char>(c));
    }
    return out;
}

bool decode_base64_flex(std::string_view s, std::vector<std::uint8_t>& out) {
    return crypto::base64_decode(strip_ws(s), out);
}

bool parse_sops_enc_field(std::string_view spec, std::vector<std::uint8_t>& ct_out,
                          std::vector<std::uint8_t>& iv_out, std::array<std::uint8_t, 16>& tag_out,
                          std::string& type_out) {
    // ENC[AES256_GCM,data:...,iv:...,tag:...,type:...]
    if (spec.size() < 16 || spec.substr(0, 15) != "ENC[AES256_GCM," || spec.back() != ']') return false;
    std::string_view inner = spec.substr(15, spec.size() - 16);
    std::string_view data_b64, iv_b64, tag_b64;
    type_out = "str";
    std::size_t pos = 0;
    while (pos < inner.size()) {
        std::size_t comma = inner.find(',', pos);
        if (comma == std::string_view::npos) comma = inner.size();
        std::string_view part = trim_sv(inner.substr(pos, comma - pos));
        const std::size_t col = part.find(':');
        if (col == std::string_view::npos) return false;
        const std::string_view k = part.substr(0, col);
        const std::string_view v = part.substr(col + 1);
        if (k == "data") data_b64 = v;
        else if (k == "iv") iv_b64 = v;
        else if (k == "tag") tag_b64 = v;
        else if (k == "type") type_out = std::string(v);
        pos = comma + 1;
    }
    std::vector<std::uint8_t> tag_vec;
    if (data_b64.empty() || iv_b64.empty() || tag_b64.empty()) return false;
    if (!decode_base64_flex(data_b64, ct_out) || !decode_base64_flex(iv_b64, iv_out) ||
        !decode_base64_flex(tag_b64, tag_vec) || tag_vec.size() != 16 || iv_out.empty()) {
        return false;
    }
    std::memcpy(tag_out.data(), tag_vec.data(), 16);
    return true;
}

// ---- The post-quantum recipient of age 1.3 (mlkem768x25519) ----

constexpr std::string_view kPqLabel = "age-encryption.org/mlkem768x25519";
constexpr std::string_view kXWingLabel = "\\.//^\\";  // draft-connolly-cfrg-xwing-kem
constexpr std::size_t kPqEncBytes = crypto::kMlKem768CtBytes + 32;
// RFC 9180: "HPKE", KEM 0x647a (MLKEM768-X25519), KDF 0x0001 (HKDF-SHA256), AEAD 0x0003 (ChaCha20-Poly1305).
constexpr std::uint8_t kPqSuite[10] = {'H', 'P', 'K', 'E', 0x64, 0x7a, 0x00, 0x01, 0x00, 0x03};
using Key32 = std::array<std::uint8_t, 32>;

struct WipedKey32 {
    Key32 b{};
    ~WipedKey32() { wipe_memory(b.data(), b.size()); }
};

// RFC 9180 LabeledExtract and LabeledExpand (one block: every length here is at most 32), over buffers of their own.
void labeled_extract(const std::uint8_t* salt, std::size_t salt_len, std::string_view label, std::string_view ikm,
                     Key32& out) {
    std::string in = "HPKE-v1";  // nothing secret: the shared secret is only ever the salt
    in.append(reinterpret_cast<const char*>(kPqSuite), sizeof(kPqSuite)).append(label).append(ikm);
    out = crypto::hmac_sha256(salt, salt_len, in.data(), in.size());
}

void labeled_expand(const Key32& prk, std::string_view label, std::string_view info, std::size_t length, Key32& out) {
    std::string in;
    in.push_back(static_cast<char>(length >> 8));
    in.push_back(static_cast<char>(length & 0xffu));
    in.append("HPKE-v1").append(reinterpret_cast<const char*>(kPqSuite), sizeof(kPqSuite)).append(label).append(info);
    in.push_back('\x01');
    out = crypto::hmac_sha256(prk.data(), prk.size(), in.data(), in.size());
}

// Opens a stanza's body with the identity's 32-byte seed. False when it is not this identity's, or malformed.
bool open_pq_stanza(const SecretBytes& seed, const std::vector<std::uint8_t>& enc, const std::vector<std::uint8_t>& body,
                    SecretBytes& file_key) {
    if (seed.size() != 32 || enc.size() != kPqEncBytes) return false;
    SecretBytes parts(96);  // the ML-KEM seed's d and z, and the X25519 key
    crypto::shake256(seed.data(), seed.size(), parts.data(), parts.size());
    std::vector<std::uint8_t> ek;
    SecretBytes dk, ss_pq;
    WipedKey32 ss_x, shared, secret, key, nonce;
    std::uint8_t pk_x[32]{};
    const std::uint8_t* ct_x = enc.data() + crypto::kMlKem768CtBytes;
    if (!crypto::mlkem768_keygen_from_seed(parts.data(), parts.data() + 32, ek, dk) ||
        !crypto::x25519_public_key(parts.data() + 64, pk_x) ||
        !crypto::mlkem768_decaps(dk.data(), dk.size(), enc.data(), crypto::kMlKem768CtBytes, ss_pq) ||
        ss_pq.size() != 32 || !crypto::x25519(parts.data() + 64, ct_x, ss_x.b.data())) {
        return false;
    }
    SecretBytes mix(32 * 4 + kXWingLabel.size());
    std::memcpy(mix.data(), ss_pq.data(), 32);
    std::memcpy(mix.data() + 32, ss_x.b.data(), 32);
    std::memcpy(mix.data() + 64, ct_x, 32);
    std::memcpy(mix.data() + 96, pk_x, 32);
    std::memcpy(mix.data() + 128, kXWingLabel.data(), kXWingLabel.size());
    shared.b = crypto::sha3_256(mix.data(), mix.size());

    Key32 psk_id_hash{}, info_hash{};
    labeled_extract(nullptr, 0, "psk_id_hash", {}, psk_id_hash);
    labeled_extract(nullptr, 0, "info_hash", kPqLabel, info_hash);
    std::string context(1, '\0');  // mode_base
    context.append(reinterpret_cast<const char*>(psk_id_hash.data()), 32);
    context.append(reinterpret_cast<const char*>(info_hash.data()), 32);
    labeled_extract(shared.b.data(), 32, "secret", {}, secret.b);
    labeled_expand(secret.b, "key", context, 32, key.b);
    labeled_expand(secret.b, "base_nonce", context, 12, nonce.b);
    return crypto::chacha20_poly1305_open(key.b.data(), nonce.b.data(), nullptr, 0, body.data(), body.size(), file_key);
}

} // namespace

Status read_legacy_account_file(const std::string& path, std::string_view secret_name,
                                std::map<std::string, SecretBytes>& entries_out) {
    if (!is_valid_secret_name(secret_name)) {
        return Status::fail(ErrorCode::invalid_argument, "invalid target secret name for legacy account import");
    }
    SecretBytes raw;
    Status rs = fs::secure_read_file(path, 16384, raw, true);
    if (!rs.ok()) return rs;

    std::string_view sv = raw.view_utf8();
    if (!sv.empty() && sv.back() == '\n') sv.remove_suffix(1);
    if (!sv.empty() && sv.back() == '\r') sv.remove_suffix(1);
    if (sv.empty()) {
        return Status::fail(ErrorCode::compat_unsupported, "legacy account secret file is empty: " + path);
    }
    for (unsigned char c : sv) {
        if (c < 0x21 || c > 0x7E) {
            return Status::fail(ErrorCode::compat_unsupported,
                                "legacy account file is not a single printable ASCII token: " + path);
        }
    }
    entries_out.emplace(std::string(secret_name), SecretBytes(sv));
    return Status::success();
}

Status decrypt_age_v1(std::string_view age_bytes, std::string_view age_secret_key, SecretBytes& plaintext_out) {
    plaintext_out.clear();
    crypto::Bech32Decoded key_dec;
    const bool decoded = crypto::bech32_decode(trim_sv(age_secret_key), key_dec);
    const bool pq = key_dec.hrp == "age-secret-key-pq-";
    if (!decoded || (!pq && key_dec.hrp != "age-secret-key-") || key_dec.data.size() != 32) {
        if (!key_dec.data.empty()) wipe_memory(key_dec.data.data(), key_dec.data.size());
        return Status::fail(ErrorCode::compat_unsupported,
                            "invalid age secret key (expected AGE-SECRET-KEY-PQ-1... or AGE-SECRET-KEY-1...)", {},
                            "AGE-SECRET-KEY-PQ-1...", "<invalid>");
    }
    SecretBytes sk(key_dec.data.data(), 32);
    wipe_memory(key_dec.data.data(), key_dec.data.size());
    std::uint8_t pk[32]{};
    if (!pq && !crypto::x25519_public_key(sk.data(), pk)) {
        return Status::fail(ErrorCode::compat_unsupported, "invalid X25519 key");
    }

    constexpr std::string_view kHdrPrefix = "age-encryption.org/v1\n";
    if (age_bytes.size() < kHdrPrefix.size() || age_bytes.substr(0, kHdrPrefix.size()) != kHdrPrefix) {
        return Status::fail(ErrorCode::compat_unsupported, "not an age-encryption.org/v1 document");
    }

    std::size_t pos = kHdrPrefix.size();
    SecretBytes file_key;
    bool found_mac = false;
    std::string_view header_through_dashes;
    std::string_view mac_b64;

    while (pos < age_bytes.size()) {
        std::size_t nl = age_bytes.find('\n', pos);
        if (nl == std::string_view::npos) break;
        std::string_view line = age_bytes.substr(pos, nl - pos);
        if (line.size() >= 3 && line.substr(0, 3) == "---") {
            if (line.size() < 5 || line[3] != ' ') {
                return Status::fail(ErrorCode::tampered_or_corrupt, "malformed age MAC line");
            }
            header_through_dashes = age_bytes.substr(0, pos + 3);
            mac_b64 = line.substr(4);
            pos = nl + 1;
            found_mac = true;
            break;
        }
        if (line.size() < 3 || line.substr(0, 3) != "-> ") {
            return Status::fail(ErrorCode::tampered_or_corrupt, "malformed age stanza line");
        }
        // Parse stanza header args and subsequent short lines (< 64 base64 chars ends body).
        std::vector<std::string_view> args;
        std::size_t a_pos = 3;
        while (a_pos <= line.size()) {
            std::size_t sp = line.find(' ', a_pos);
            if (sp == std::string_view::npos) {
                args.push_back(line.substr(a_pos));
                break;
            }
            args.push_back(line.substr(a_pos, sp - a_pos));
            a_pos = sp + 1;
        }
        pos = nl + 1;
        std::string body_b64;
        while (pos < age_bytes.size()) {
            std::size_t bnl = age_bytes.find('\n', pos);
            if (bnl == std::string_view::npos) return Status::fail(ErrorCode::tampered_or_corrupt, "truncated stanza");
            std::string_view bline = age_bytes.substr(pos, bnl - pos);
            pos = bnl + 1;
            body_b64.append(bline.data(), bline.size());
            if (bline.size() < 64) break;
        }

        if (pq && args[0] == "mlkem768x25519" && args.size() == 2 && file_key.empty()) {
            std::vector<std::uint8_t> enc, body;
            SecretBytes fk;
            if (decode_base64_flex(args[1], enc) && decode_base64_flex(body_b64, body) &&
                open_pq_stanza(sk, enc, body, fk) && fk.size() == 16) {
                file_key = std::move(fk);
            }
        }
        if (!pq && args[0] == "X25519" && args.size() == 2 && file_key.empty()) {
            std::vector<std::uint8_t> epk, wrapped;
            if (!decode_base64_flex(args[1], epk) || epk.size() != 32 || !decode_base64_flex(body_b64, wrapped)) {
                continue;
            }
            SecretBytes ss(32);
            if (!crypto::x25519(sk.data(), epk.data(), ss.data())) continue;
            std::uint8_t salt[64];
            std::memcpy(salt, epk.data(), 32);
            std::memcpy(salt + 32, pk, 32);
            constexpr std::string_view kInfo = "age-encryption.org/v1/X25519";
            SecretBytes wrap_key(32);
            if (!crypto::hkdf_sha256(salt, 64, ss.data(), 32, kInfo.data(), kInfo.size(), wrap_key.data(), 32)) {
                continue;
            }
            std::uint8_t zero_nonce[12]{};
            SecretBytes fk;
            if (crypto::chacha20_poly1305_open(wrap_key.data(), zero_nonce, nullptr, 0, wrapped.data(), wrapped.size(),
                                               fk) &&
                fk.size() == 16) {
                file_key = std::move(fk);
            }
        }
    }

    if (!found_mac) return Status::fail(ErrorCode::tampered_or_corrupt, "age document missing --- MAC separator");
    if (file_key.empty()) {
        return Status::fail(ErrorCode::auth_failed, "provided age key did not match any recipient stanza");
    }

    // Verify header HMAC
    constexpr std::string_view kHdrInfo = "header";
    SecretBytes hmac_key(32);
    if (!crypto::hkdf_sha256(nullptr, 0, file_key.data(), file_key.size(), kHdrInfo.data(), kHdrInfo.size(),
                             hmac_key.data(), 32)) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "HKDF header error");
    }
    auto expected_mac = crypto::hmac_sha256(hmac_key.data(), 32, header_through_dashes.data(),
                                            header_through_dashes.size());
    std::vector<std::uint8_t> got_mac;
    if (!decode_base64_flex(mac_b64, got_mac) || got_mac.size() != 32 ||
        !crypto::ct_equal(expected_mac.data(), got_mac.data(), 32)) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "age header MAC verification failed");
    }

    // Decrypt age STREAM payload
    std::string_view payload = age_bytes.substr(pos);
    if (payload.size() < 16 + crypto::kTagBytes) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "age payload too short");
    }
    const std::uint8_t* nonce16 = reinterpret_cast<const std::uint8_t*>(payload.data());
    constexpr std::string_view kPayloadInfo = "payload";
    SecretBytes stream_key(32);
    if (!crypto::hkdf_sha256(nonce16, 16, file_key.data(), file_key.size(), kPayloadInfo.data(), kPayloadInfo.size(),
                             stream_key.data(), 32)) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "HKDF payload error");
    }

    std::size_t off = 16;
    std::uint64_t chunk_ctr = 0;
    std::vector<std::uint8_t> plain_buf;
    plain_buf.reserve(payload.size());  // it never grows: a grown vector would leave the plaintext in freed memory
    constexpr std::size_t kMaxChunk = 65536 + crypto::kTagBytes;
    while (off < payload.size()) {
        const std::size_t rem = payload.size() - off;
        const std::size_t take = std::min(rem, kMaxChunk);
        const bool is_last = (off + take == payload.size());
        std::uint8_t nonce12[12]{};
        for (int b = 0; b < 8; ++b) nonce12[10 - b] = static_cast<std::uint8_t>((chunk_ctr >> (8 * b)) & 0xFFu);
        nonce12[11] = is_last ? 1u : 0u;
        SecretBytes chunk_pt;
        if (!crypto::chacha20_poly1305_open(stream_key.data(), nonce12, nullptr, 0,
                                            reinterpret_cast<const std::uint8_t*>(payload.data() + off), take,
                                            chunk_pt)) {
            if (!plain_buf.empty()) wipe_memory(plain_buf.data(), plain_buf.size());
            return Status::fail(ErrorCode::tampered_or_corrupt, "age STREAM chunk authentication failed");
        }
        plain_buf.insert(plain_buf.end(), chunk_pt.data(), chunk_pt.data() + chunk_pt.size());
        off += take;
        ++chunk_ctr;
    }
    plaintext_out = SecretBytes(std::move(plain_buf));
    return Status::success();
}

std::vector<std::string_view> age_identities_of(const SecretBytes& key_file) {
    std::vector<std::string_view> out;
    std::string_view rest = key_file.view_utf8();
    while (!rest.empty()) {
        const std::size_t nl = std::min(rest.find('\n'), rest.size());
        const std::string_view line = trim_sv(rest.substr(0, nl));
        rest.remove_prefix(std::min(nl + 1, rest.size()));
        if (!line.empty() && line.front() != '#') out.push_back(line);
    }
    return out;
}

Status import_sops(std::string_view sops_doc, std::string_view age_secret_key,
                   std::map<std::string, SecretBytes>& entries_out) {
    entries_out.clear();
    // Each recipient has the 32-byte data key in an armored age file of its own.
    constexpr std::string_view kBegin = "-----BEGIN AGE ENCRYPTED FILE-----";
    constexpr std::string_view kEnd = "-----END AGE ENCRYPTED FILE-----";
    SecretBytes data_key;
    Status opened = Status::fail(ErrorCode::compat_unsupported, "no armored AGE data-key block found in SOPS document");
    for (std::size_t at = 0;;) {
        const auto bpos = sops_doc.find(kBegin, at);
        if (bpos == std::string_view::npos) break;
        const auto epos = sops_doc.find(kEnd, bpos + kBegin.size());
        if (epos == std::string_view::npos) {
            return Status::fail(ErrorCode::tampered_or_corrupt, "SOPS age armor without an end");
        }
        at = epos + kEnd.size();
        std::vector<std::uint8_t> raw_age;
        if (!decode_base64_flex(sops_doc.substr(bpos + kBegin.size(), epos - (bpos + kBegin.size())), raw_age)) {
            return Status::fail(ErrorCode::tampered_or_corrupt, "invalid base64 in SOPS age armor");
        }
        opened = decrypt_age_v1(std::string_view(reinterpret_cast<const char*>(raw_age.data()), raw_age.size()),
                                age_secret_key, data_key);
        if (opened.ok()) break;
        if (opened.code != ErrorCode::auth_failed) return opened;  // auth_failed: another recipient's
    }
    if (!opened.ok()) return opened;
    if (data_key.size() != 32) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "unexpected SOPS data key length (expected 32 bytes)");
    }

    // Parse top-level ENC[AES256_GCM,...] fields and optional lastmodified / mac verification.
    std::string lastmodified;
    std::string mac_spec;
    std::string mac_input;
    mac_input.reserve(sops_doc.size());  // the values are shorter than what holds them: it never grows, and is wiped
    bool in_sops = false;

    std::istringstream iss{std::string(sops_doc)};
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string_view sv = trim_sv(line);
        if (sv.empty() || sv[0] == '#') continue;
        if (!line.empty() && line[0] != ' ' && line[0] != '\t' && line[0] != '-') {
            in_sops = (sv == "sops:" || sv.substr(0, 6) == "\"sops\"");
        }
        const auto col = sv.find(':');
        if (col == std::string_view::npos) continue;
        std::string_view key = trim_sv(sv.substr(0, col));
        std::string_view val = trim_sv(sv.substr(col + 1));
        if (!key.empty() && key.front() == '"' && key.back() == '"' && key.size() >= 2) {
            key = key.substr(1, key.size() - 2);
        }
        if (!val.empty() && val.back() == ',') val.remove_suffix(1);
        val = trim_sv(val);
        if (!val.empty() && val.front() == '"' && val.back() == '"' && val.size() >= 2) {
            val = val.substr(1, val.size() - 2);
        }
        if (in_sops) {
            if (key == "lastmodified") lastmodified = std::string(val);
            else if (key == "mac") mac_spec = std::string(val);
            continue;
        }
        if (val.size() >= 4 && val.substr(0, 4) == "ENC[") {
            std::vector<std::uint8_t> ct, iv;
            std::array<std::uint8_t, 16> tag{};
            std::string type;
            if (!parse_sops_enc_field(val, ct, iv, tag, type)) {
                entries_out.clear();
                return Status::fail(ErrorCode::tampered_or_corrupt, "invalid SOPS ENC[...] field for key " + std::string(key));
            }
            const std::string aad = std::string(key) + ":";
            SecretBytes pt;
            if (!crypto::aes256_gcm_open(data_key.data(), iv.data(), iv.size(), aad.data(), aad.size(),
                                         ct.data(), ct.size(), tag.data(), pt)) {
                entries_out.clear();
                return Status::fail(ErrorCode::tampered_or_corrupt,
                                    "SOPS AES-256-GCM decryption failed for key " + std::string(key));
            }
            mac_input.append(reinterpret_cast<const char*>(pt.data()), pt.size());
            if (is_valid_secret_name(key)) entries_out.emplace(std::string(key), std::move(pt));
        }
    }

    auto wipe_mac_input = [&]() {
        if (!mac_input.empty()) {
            wipe_memory(mac_input.data(), mac_input.size());
            mac_input.clear();
        }
    };

    // Refuse SOPS files with stripped mac or lastmodified fields (security.md L9: never silently bypass MAC).
    if (mac_spec.empty() || lastmodified.empty()) {
        wipe_mac_input();
        entries_out.clear();
        return Status::fail(ErrorCode::tampered_or_corrupt,
                            "SOPS file missing required mac or lastmodified field");
    }

    {
        std::vector<std::uint8_t> ct, iv;
        std::array<std::uint8_t, 16> tag{};
        std::string type;
        if (!parse_sops_enc_field(mac_spec, ct, iv, tag, type)) {
            wipe_mac_input();
            entries_out.clear();
            return Status::fail(ErrorCode::tampered_or_corrupt, "corrupt SOPS mac field");
        }
        SecretBytes mac_pt;
        if (!crypto::aes256_gcm_open(data_key.data(), iv.data(), iv.size(), lastmodified.data(), lastmodified.size(),
                                     ct.data(), ct.size(), tag.data(), mac_pt)) {
            wipe_mac_input();
            entries_out.clear();
            return Status::fail(ErrorCode::tampered_or_corrupt, "SOPS mac AES-256-GCM check failed");
        }
        // SOPS computes SHA-512 over concatenated plaintext values encoded in uppercase hex
        auto digest = crypto::sha512(mac_input.data(), mac_input.size());
        std::string upper_hex = crypto::hex_encode(digest.data(), digest.size());
        for (char& ch : upper_hex) {
            if (ch >= 'a' && ch <= 'f') ch = static_cast<char>(ch - 'a' + 'A');
        }
        const bool mac_ok = mac_pt.size() == upper_hex.size() &&
                            crypto::ct_equal(mac_pt.data(), upper_hex.data(), upper_hex.size());
        wipe_memory(upper_hex.data(), upper_hex.size());
        wipe_memory(digest.data(), digest.size());
        wipe_mac_input();
        if (!mac_ok) {
            entries_out.clear();
            return Status::fail(ErrorCode::tampered_or_corrupt, "SOPS MAC digest mismatch (file modified)");
        }
    }
    return Status::success();
}

Status parse_legacy_kv_bundle(std::string_view text, std::map<std::string, SecretBytes>& entries_out) {
    entries_out.clear();
    std::string_view s = trim_sv(text);
    if (s.empty()) return Status::fail(ErrorCode::compat_unsupported, "empty legacy bundle");
    if (s.front() == '{' && s.back() == '}') {
        std::size_t pos = 1;
        while (pos + 1 < s.size()) {
            while (pos + 1 < s.size() && (s[pos] == ' ' || s[pos] == '\n' || s[pos] == '\r' || s[pos] == '\t' || s[pos] == ',')) ++pos;
            if (s[pos] == '}') break;
            if (s[pos] != '"') return Status::fail(ErrorCode::compat_unsupported, "invalid JSON legacy key");
            ++pos;
            std::size_t kend = s.find('"', pos);
            if (kend == std::string_view::npos) return Status::fail(ErrorCode::compat_unsupported, "unterminated JSON key");
            std::string_view key = s.substr(pos, kend - pos);
            pos = kend + 1;
            while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t')) ++pos;
            if (pos >= s.size() || s[pos] != ':') return Status::fail(ErrorCode::compat_unsupported, "expected ':'");
            ++pos;
            while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t')) ++pos;
            if (pos >= s.size() || s[pos] != '"') return Status::fail(ErrorCode::compat_unsupported, "expected string value");
            ++pos;
            std::string val;
            while (pos < s.size() && s[pos] != '"') {
                if (s[pos] == '\\' && pos + 1 < s.size()) ++pos;
                val.push_back(s[pos++]);
            }
            if (pos >= s.size() || s[pos] != '"') return Status::fail(ErrorCode::compat_unsupported, "unterminated JSON value");
            ++pos;
            if (!is_valid_secret_name(key)) {
                entries_out.clear();
                return Status::fail(ErrorCode::invalid_argument, "invalid legacy secret name: " + std::string(key));
            }
            entries_out.emplace(std::string(key), SecretBytes(val));
            wipe_memory(val.data(), val.size());
        }
        return Status::success();
    }

    std::istringstream iss{std::string(s)};
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string_view sv = trim_sv(line);
        if (sv.empty() || sv[0] == '#') continue;
        std::size_t sep = sv.find('=');
        if (sep == std::string_view::npos) sep = sv.find(':');
        if (sep == std::string_view::npos) continue;
        std::string_view k = trim_sv(sv.substr(0, sep));
        std::string_view v = trim_sv(sv.substr(sep + 1));
        if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') || (v.front() == '\'' && v.back() == '\''))) {
            v = v.substr(1, v.size() - 2);
        }
        if (!is_valid_secret_name(k)) {
            entries_out.clear();
            return Status::fail(ErrorCode::invalid_argument, "invalid legacy secret name: " + std::string(k));
        }
        entries_out.emplace(std::string(k), SecretBytes(v));
    }
    return Status::success();
}

Status migrate_entries_to_pq_vault(VaultStore& vault, std::string_view seat, const PqIdentity& seat_key,
                                   const std::map<std::string, SecretBytes>& entries, std::size_t* imported_count) {
    if (imported_count) *imported_count = 0;
    Status pending_err;
    for (const auto& [name, val] : entries) {
        Status s = vault.accept_secret(seat, name, val, seat_key, 256);
        if (s.ok()) {
            if (imported_count) ++(*imported_count);
        } else if (s.code == ErrorCode::held_pending_durability) {
            if (imported_count) ++(*imported_count);
            if (pending_err.ok()) pending_err = s;
        } else {
            return s;
        }
    }
    return pending_err.ok() ? Status::success() : pending_err;
}

} // namespace nexus::app::vault::compat
