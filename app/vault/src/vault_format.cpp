#include "nexus/vault/format.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace nexus::app::vault {
namespace {

constexpr std::string_view kVaultMagic = "NXVAULT2";
constexpr std::string_view kKeyPrefix = "NXKEY-SECRET-V2-";
constexpr std::uint8_t kCipherChaCha20Poly1305 = 1;
constexpr std::uint8_t kKemMlKem768X25519 = 1;
constexpr std::size_t kMaxSeatBytes = 64;
constexpr std::size_t kMaxRecipients = 16;
constexpr std::size_t kMaxPayloadBytes = 8u * 1024u * 1024u;
// Payload encoding limits. parse_payload refuses anything past these, so seal_vault_v2 must refuse the same
// payloads up front: a vault sealed past them could never be opened again (whole-seat lockout).
constexpr std::size_t kMaxSecrets = 4096;
constexpr std::size_t kMaxKeySeeds = 256;
constexpr std::size_t kMaxEntryNameBytes = 0xFFFFu; // u16 length prefix
constexpr std::size_t kMaxSecretValueBytes = 65536;
constexpr std::size_t kMaxKeySeedBytes = 4096;

bool starts_with(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.substr(0, p.size()) == p;
}

void append_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}

void append_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
}

void append_u64(std::vector<std::uint8_t>& out, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
}

bool read_u16(const std::uint8_t*& p, const std::uint8_t* end, std::uint16_t& v) {
    if (end - p < 2) return false;
    v = static_cast<std::uint16_t>(p[0] | (std::uint16_t(p[1]) << 8));
    p += 2;
    return true;
}

bool read_u32(const std::uint8_t*& p, const std::uint8_t* end, std::uint32_t& v) {
    if (end - p < 4) return false;
    v = static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
        (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
    p += 4;
    return true;
}

bool read_u64(const std::uint8_t*& p, const std::uint8_t* end, std::uint64_t& v) {
    if (end - p < 8) return false;
    v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    p += 8;
    return true;
}

std::array<std::uint8_t, 32> hybrid_wrap_key(const std::uint8_t ss_kem[32], const std::uint8_t ss_x[32],
                                             const std::uint8_t* ct_kem, const std::uint8_t epk_x[32],
                                             const std::uint8_t pk_x[32], std::string_view seat) {
    static constexpr std::string_view kDom = "NXVAULT2-HYBRID-MLKEM768-X25519";
    std::vector<std::uint8_t> in;
    in.reserve(kDom.size() + 32 + 32 + crypto::kMlKem768CtBytes + 32 + 32 + seat.size());
    in.insert(in.end(), kDom.begin(), kDom.end());
    in.insert(in.end(), ss_kem, ss_kem + 32);
    in.insert(in.end(), ss_x, ss_x + 32);
    in.insert(in.end(), ct_kem, ct_kem + crypto::kMlKem768CtBytes);
    in.insert(in.end(), epk_x, epk_x + 32);
    in.insert(in.end(), pk_x, pk_x + 32);
    in.insert(in.end(), seat.begin(), seat.end());
    auto key = crypto::sha3_256(in.data(), in.size());
    wipe_memory(in.data(), in.size());
    return key;
}

// The one statement of what parse_payload can read back; seal_vault_v2 refuses everything else.
bool payload_within_format_limits(const VaultPayload& payload, std::string& why) {
    if (payload.secrets.size() > kMaxSecrets) {
        why = "too many secrets for one seat vault (" + std::to_string(payload.secrets.size()) + " > " +
              std::to_string(kMaxSecrets) + ")";
        return false;
    }
    if (payload.key_seeds.size() > kMaxKeySeeds) {
        why = "too many minted key seeds for one seat vault (" + std::to_string(payload.key_seeds.size()) + " > " +
              std::to_string(kMaxKeySeeds) + ")";
        return false;
    }
    for (const auto& [name, val] : payload.secrets) {
        if (name.empty() || name.size() > kMaxEntryNameBytes) {
            why = "secret name length out of range";
            return false;
        }
        if (val.size() > kMaxSecretValueBytes) {
            why = "secret value exceeds " + std::to_string(kMaxSecretValueBytes) + " bytes";
            return false;
        }
    }
    for (const auto& [kname, seed] : payload.key_seeds) {
        if (kname.empty() || kname.size() > kMaxEntryNameBytes) {
            why = "key seed name length out of range";
            return false;
        }
        if (seed.size() > kMaxKeySeedBytes) {
            why = "key seed exceeds " + std::to_string(kMaxKeySeedBytes) + " bytes";
            return false;
        }
    }
    return true;
}

void serialize_payload(const VaultPayload& payload, SecretBytes& out) {
    std::vector<std::uint8_t> raw;
    raw.reserve(512);
    append_u64(raw, payload.generation);
    append_u32(raw, static_cast<std::uint32_t>(payload.secrets.size()));
    for (const auto& [name, val] : payload.secrets) {
        append_u16(raw, static_cast<std::uint16_t>(name.size()));
        raw.insert(raw.end(), name.begin(), name.end());
        append_u32(raw, static_cast<std::uint32_t>(val.size()));
        raw.insert(raw.end(), val.data(), val.data() + val.size());
    }
    append_u32(raw, static_cast<std::uint32_t>(payload.key_seeds.size()));
    for (const auto& [kname, seed] : payload.key_seeds) {
        append_u16(raw, static_cast<std::uint16_t>(kname.size()));
        raw.insert(raw.end(), kname.begin(), kname.end());
        append_u32(raw, static_cast<std::uint32_t>(seed.size()));
        raw.insert(raw.end(), seed.data(), seed.data() + seed.size());
    }
    out = SecretBytes(std::move(raw));
}

bool parse_payload(const SecretBytes& pt, VaultPayload& out) {
    const std::uint8_t* p = pt.data();
    const std::uint8_t* end = p + pt.size();
    out = VaultPayload{};
    if (!read_u64(p, end, out.generation)) return false;

    std::uint32_t n_sec = 0;
    if (!read_u32(p, end, n_sec) || n_sec > kMaxSecrets) return false;
    for (std::uint32_t i = 0; i < n_sec; ++i) {
        std::uint16_t nlen = 0;
        if (!read_u16(p, end, nlen) || nlen == 0 || end - p < nlen) return false;
        std::string name(reinterpret_cast<const char*>(p), nlen);
        p += nlen;
        std::uint32_t vlen = 0;
        if (!read_u32(p, end, vlen) || vlen > kMaxSecretValueBytes || static_cast<std::size_t>(end - p) < vlen) return false;
        out.secrets.emplace(std::move(name), SecretBytes(p, vlen));
        p += vlen;
    }

    std::uint32_t n_keys = 0;
    if (!read_u32(p, end, n_keys) || n_keys > kMaxKeySeeds) return false;
    for (std::uint32_t i = 0; i < n_keys; ++i) {
        std::uint16_t klen = 0;
        if (!read_u16(p, end, klen) || klen == 0 || end - p < klen) return false;
        std::string kname(reinterpret_cast<const char*>(p), klen);
        p += klen;
        std::uint32_t slen = 0;
        if (!read_u32(p, end, slen) || slen > kMaxKeySeedBytes || static_cast<std::size_t>(end - p) < slen) return false;
        out.key_seeds.emplace(std::move(kname), SecretBytes(p, slen));
        p += slen;
    }
    return p == end;
}

} // namespace

bool is_valid_seat_name(std::string_view name) {
    if (name.empty() || name.size() > kMaxSeatBytes) return false;
    if (name == "." || name == "..") return false;
    // "recovery" is reserved for the recovery identity label, not an AI seat
    std::string lower(name);
    for (char& c : lower) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (lower == "recovery") return false;
    for (unsigned char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

bool is_valid_secret_name(std::string_view name) {
    if (name.empty() || name.size() > 128) return false;
    const unsigned char first = static_cast<unsigned char>(name[0]);
    if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') || first == '_')) return false;
    for (unsigned char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return true;
}

Status validate_pq_recipient(std::string_view recipient, PqPublicKey* out, std::string_view context_seat) {
    const std::string seat_s(context_seat);
    if (recipient.empty()) {
        return Status::fail(ErrorCode::classical_recipient_refused, "empty recipient refused under post-quantum policy",
                            seat_s, "nxpq1... or age1pq1...", "<empty>",
                            "generate a hybrid ML-KEM-768+X25519 recipient (nxpq1... / age1pq1...)");
    }
    if (starts_with(recipient, "age1") && !starts_with(recipient, "age1pq1")) {
        return Status::fail(ErrorCode::classical_recipient_refused,
                            "classical X25519 age recipient refused; nexus vault requires post-quantum hybrid recipients only",
                            seat_s, "nxpq1... or age1pq1...", std::string(recipient),
                            "replace classic recipient with a post-quantum ML-KEM-768+X25519 key (nxpq1... / age1pq1...)");
    }
    if (starts_with(recipient, "ssh-rsa") || starts_with(recipient, "ssh-ed25519") ||
        starts_with(recipient, "ecdsa-") || starts_with(recipient, "pgp:") || starts_with(recipient, "x25519:")) {
        return Status::fail(ErrorCode::classical_recipient_refused,
                            "classical recipient refused; only ML-KEM-768+X25519 post-quantum recipients are accepted",
                            seat_s, "nxpq1... or age1pq1...", std::string(recipient),
                            "provision a post-quantum seat identity (nxpq1...) for this seat");
    }

    crypto::Bech32Decoded dec;
    if (!crypto::bech32_decode(recipient, dec)) {
        return Status::fail(ErrorCode::invalid_argument, "invalid bech32 post-quantum recipient", seat_s,
                            "nxpq1... or age1pq1...", std::string(recipient),
                            "supply a valid bech32 post-quantum recipient encoding ML-KEM-768 + X25519 (1216 bytes)");
    }
    if (dec.hrp != "nxpq" && dec.hrp != "age1pq") {
        return Status::fail(ErrorCode::classical_recipient_refused,
                            "unsupported or non-post-quantum recipient prefix '" + dec.hrp + "'",
                            seat_s, "nxpq1... or age1pq1...", std::string(recipient),
                            "re-generate key with post-quantum ML-KEM-768+X25519 recipient");
    }
    if (dec.data.size() != crypto::kMlKem768EkBytes + 32) {
        return Status::fail(ErrorCode::invalid_argument,
                            "invalid hybrid post-quantum public key length", seat_s,
                            "1216 bytes (ML-KEM-768 + X25519)", std::to_string(dec.data.size()) + " bytes",
                            "regenerate the seat PQ identity");
    }
    if (!crypto::mlkem768_validate_ek(dec.data.data(), crypto::kMlKem768EkBytes)) {
        return Status::fail(ErrorCode::invalid_argument,
                            "post-quantum recipient failed FIPS 203 ML-KEM-768 encapsulation key check", seat_s,
                            "valid ML-KEM-768 ek", std::string(recipient), "regenerate the seat PQ identity");
    }
    std::uint8_t zeros[32]{};
    if (crypto::ct_equal(dec.data.data() + crypto::kMlKem768EkBytes, zeros, 32)) {
        return Status::fail(ErrorCode::invalid_argument, "degenerate zero X25519 public key in PQ recipient", seat_s);
    }

    if (out) {
        std::memcpy(out->mlkem_ek.data(), dec.data.data(), crypto::kMlKem768EkBytes);
        std::memcpy(out->x25519_pk.data(), dec.data.data() + crypto::kMlKem768EkBytes, 32);
        out->bech32 = std::string(recipient);
        for (char& ch : out->bech32) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return Status::success();
}

Status validate_pq_recipients(const std::vector<std::string>& recipients, std::vector<PqPublicKey>* out,
                              std::string_view context_seat) {
    if (recipients.empty()) {
        return Status::fail(ErrorCode::invalid_argument, "recipient list must not be empty",
                            std::string(context_seat), "at least one nxpq1.../age1pq1... recipient", "<none>",
                            "register at least one post-quantum seat recipient");
    }
    if (recipients.size() > kMaxRecipients) {
        return Status::fail(ErrorCode::invalid_argument, "too many recipients");
    }

    std::size_t pq_count = 0;
    Status first_non_pq;
    std::set<std::string> seen;
    std::vector<PqPublicKey> parsed;
    parsed.reserve(recipients.size());
    for (const auto& r : recipients) {
        PqPublicKey pk;
        Status s = validate_pq_recipient(r, &pk, context_seat);
        if (s.ok()) {
            ++pq_count;
            if (!seen.insert(pk.bech32).second) {
                return Status::fail(ErrorCode::duplicate_recipient, "duplicate recipient in seal list",
                                    std::string(context_seat), {}, pk.bech32, "remove duplicate recipient");
            }
            parsed.push_back(std::move(pk));
        } else if (first_non_pq.ok()) {
            first_non_pq = s;
        }
    }
    if (!first_non_pq.ok()) {
        if (pq_count > 0) {
            return Status::fail(ErrorCode::mixed_recipients_refused,
                                "mixed post-quantum and non-post-quantum/classical recipients refused (" +
                                    first_non_pq.message + ")",
                                std::string(context_seat), "post-quantum recipients only",
                                first_non_pq.got_recipient,
                                "rekey all seats to post-quantum recipients before sealing");
        }
        return first_non_pq;
    }
    if (out) *out = std::move(parsed);
    return Status::success();
}

Status identity_from_seed(const std::uint8_t seed[64], PqIdentity& out, std::string_view hrp) {
    if (!seed || (hrp != "nxpq" && hrp != "age1pq")) {
        return Status::fail(ErrorCode::invalid_argument, "invalid seed or PQ HRP");
    }
    out.seed.assign(seed, 64);

    // Derive deterministic ML-KEM-768 seed (d || z = 64B) and X25519 scalar (32B) using SHAKE256
    static constexpr std::string_view kDom = "NXVAULT2-ID-EXPAND";
    std::vector<std::uint8_t> xof_in(kDom.size() + 64);
    std::memcpy(xof_in.data(), kDom.data(), kDom.size());
    std::memcpy(xof_in.data() + kDom.size(), seed, 64);
    SecretBytes expanded(96);
    crypto::shake256(xof_in.data(), xof_in.size(), expanded.data(), expanded.size());
    wipe_memory(xof_in.data(), xof_in.size());

    if (!crypto::mlkem768_keygen_from_seed(expanded.data(), expanded.data() + 32, out.mlkem_ek, out.mlkem_dk)) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "ML-KEM-768 keygen failed");
    }
    out.x25519_sk.assign(expanded.data() + 64, 32);
    if (!crypto::x25519_public_key(out.x25519_sk.data(), out.x25519_pk.data())) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "X25519 keygen failed");
    }

    std::memcpy(out.pub.mlkem_ek.data(), out.mlkem_ek.data(), crypto::kMlKem768EkBytes);
    out.pub.x25519_pk = out.x25519_pk;
    std::vector<std::uint8_t> combined(crypto::kMlKem768EkBytes + 32);
    std::memcpy(combined.data(), out.mlkem_ek.data(), crypto::kMlKem768EkBytes);
    std::memcpy(combined.data() + crypto::kMlKem768EkBytes, out.x25519_pk.data(), 32);
    out.pub.bech32 = crypto::bech32_encode(hrp, combined.data(), combined.size(), hrp == "nxpq");
    return Status::success();
}

Status generate_pq_identity(PqIdentity& out, std::string_view hrp) {
    SecretBytes seed(64);
    if (!crypto::random_bytes(seed.data(), 64)) {
        return Status::fail(ErrorCode::io_error, "CSPRNG failure generating PQ identity");
    }
    return identity_from_seed(seed.data(), out, hrp);
}

namespace {

std::array<std::uint8_t, 32> derive_nxkey_auth_key(const std::uint8_t seed[64]) {
    static constexpr std::string_view kDom = "NXKEY-V2-SELF-AUTH";
    std::uint8_t buf[18 + 64];
    std::memcpy(buf, kDom.data(), kDom.size());
    std::memcpy(buf + kDom.size(), seed, 64);
    auto k = crypto::sha3_256(buf, sizeof(buf));
    wipe_memory(buf, sizeof(buf));
    return k;
}

std::string build_nxkey_aad(std::string_view hrp, std::string_view pub_bech32) {
    return "NXKEY-SECRET-V2-AAD:" + std::string(hrp) + ":" + std::string(pub_bech32);
}

} // namespace

std::string encode_private_identity(const PqIdentity& id) {
    const std::string_view hrp = starts_with(id.pub.bech32, "age1pq1") ? "age1pq" : "nxpq";
    const std::uint8_t hrp_tag = (hrp == "age1pq") ? 0x02u : 0x01u;
    auto ak = derive_nxkey_auth_key(id.seed.data());
    const std::uint8_t zero_nonce[12]{};
    const std::string aad = build_nxkey_aad(hrp, id.pub.bech32);
    std::vector<std::uint8_t> ct_tag;
    (void)crypto::chacha20_poly1305_seal(ak.data(), zero_nonce,
                                         reinterpret_cast<const std::uint8_t*>(aad.data()), aad.size(),
                                         &hrp_tag, 1, ct_tag);
    wipe_memory(ak.data(), ak.size());

    std::vector<std::uint8_t> packed(64 + ct_tag.size());
    std::memcpy(packed.data(), id.seed.data(), 64);
    std::memcpy(packed.data() + 64, ct_tag.data(), ct_tag.size());
    std::string out = "# pq_recipient: " + id.pub.bech32 + "\n" + std::string(kKeyPrefix) +
                      crypto::base64_encode(packed.data(), packed.size(), false) + "\n";
    wipe_memory(packed.data(), packed.size());
    return out;
}

Status decode_private_identity(std::string_view text, PqIdentity& out) {
    std::size_t pos = 0;
    std::string comment_rec;
    while (pos < text.size()) {
        std::size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) nl = text.size();
        std::string_view line = text.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        pos = nl + 1;
        if (line.empty()) continue;
        if (starts_with(line, "# pq_recipient: ")) {
            comment_rec = std::string(line.substr(16));
            continue;
        }
        if (line[0] == '#') continue;
        if (starts_with(line, "AGE-SECRET-KEY-1")) {
            return Status::fail(ErrorCode::classical_recipient_refused,
                                "classical age private key refused for post-quantum vault seat", {}, "NXKEY-SECRET-V2",
                                "AGE-SECRET-KEY-1", "create a post-quantum seat key instead");
        }
        if (starts_with(line, kKeyPrefix)) {
            std::vector<std::uint8_t> raw;
            if (!crypto::base64_decode(line.substr(kKeyPrefix.size()), raw) || raw.size() != 64 + 1 + crypto::kTagBytes) {
                if (!raw.empty()) wipe_memory(raw.data(), raw.size());
                return Status::fail(ErrorCode::tampered_or_corrupt, "corrupt or unauthenticated NXKEY-SECRET-V2 payload");
            }
            auto ak = derive_nxkey_auth_key(raw.data());
            const std::uint8_t zero_nonce[12]{};
            bool authed = false;
            for (std::string_view cand_hrp : {std::string_view("nxpq"), std::string_view("age1pq")}) {
                PqIdentity cand;
                if (!identity_from_seed(raw.data(), cand, cand_hrp).ok()) continue;
                const std::string aad = build_nxkey_aad(cand_hrp, cand.pub.bech32);
                SecretBytes pt;
                if (crypto::chacha20_poly1305_open(ak.data(), zero_nonce,
                                                   reinterpret_cast<const std::uint8_t*>(aad.data()), aad.size(),
                                                   raw.data() + 64, raw.size() - 64, pt)) {
                    const std::uint8_t expected_tag = (cand_hrp == "age1pq") ? 0x02u : 0x01u;
                    if (pt.size() == 1 && pt.data()[0] == expected_tag) {
                        out = std::move(cand);
                        authed = true;
                        break;
                    }
                }
            }
            wipe_memory(ak.data(), ak.size());
            wipe_memory(raw.data(), raw.size());
            if (!authed) {
                return Status::fail(ErrorCode::tampered_or_corrupt,
                                    "NXKEY-SECRET-V2 HRP/recipient AEAD authentication failed");
            }
            if (!comment_rec.empty() && comment_rec != out.pub.bech32) {
                out = PqIdentity{};
                return Status::fail(ErrorCode::tampered_or_corrupt,
                                    "pq_recipient header does not match authenticated NXKEY-SECRET-V2 identity");
            }
            return Status::success();
        }
        return Status::fail(ErrorCode::invalid_argument, "unrecognized vault key format");
    }
    return Status::fail(ErrorCode::missing_key, "no NXKEY-SECRET-V2 private key line found");
}

Status seal_vault_v2(std::string_view seat, const std::vector<PqPublicKey>& recipients,
                     const VaultPayload& payload, std::vector<std::uint8_t>& blob_out,
                     std::size_t symmetric_bits) {
    if (symmetric_bits != 256) {
        return Status::fail(ErrorCode::weak_cipher_refused,
                            "only 256-bit symmetric AEAD is permitted under post-quantum policy (got " +
                                std::to_string(symmetric_bits) + "-bit)",
                            std::string(seat), "256-bit AEAD (ChaCha20-Poly1305 / AES-256-GCM)",
                            std::to_string(symmetric_bits) + "-bit",
                            "use 256-bit ChaCha20-Poly1305 or AES-256-GCM");
    }
    if (!is_valid_seat_name(seat)) {
        return Status::fail(ErrorCode::invalid_argument, "invalid seat name for sealing", std::string(seat));
    }
    if (recipients.empty() || recipients.size() > kMaxRecipients) {
        return Status::fail(ErrorCode::invalid_argument, "invalid recipient count", std::string(seat));
    }
    std::vector<std::string> raw_recs;
    raw_recs.reserve(recipients.size());
    for (const auto& r : recipients) raw_recs.push_back(r.bech32);
    Status vs = validate_pq_recipients(raw_recs, nullptr, seat);
    if (!vs.ok()) return vs;
    if (std::string why; !payload_within_format_limits(payload, why)) {
        return Status::fail(ErrorCode::invalid_argument,
                            "refusing to seal a vault payload that could not be opened again: " + why,
                            std::string(seat), {}, {}, "remove unused secrets or minted keys from this seat first");
    }

    SecretBytes dek(crypto::kAeadKeyBytes);
    if (!crypto::random_bytes(dek.data(), dek.size())) {
        return Status::fail(ErrorCode::io_error, "CSPRNG failure generating 256-bit DEK");
    }

    SecretBytes pt;
    serialize_payload(payload, pt);
    if (pt.size() > kMaxPayloadBytes) {
        return Status::fail(ErrorCode::invalid_argument, "vault payload exceeds max size");
    }

    std::vector<std::uint8_t> header;
    header.reserve(256 + recipients.size() * 1400);
    header.insert(header.end(), kVaultMagic.begin(), kVaultMagic.end());
    header.push_back(kCipherChaCha20Poly1305);
    header.push_back(255); // encodes >= 256 bits cleanly; explicit 256 in next u16
    append_u16(header, 256);
    append_u64(header, payload.generation);
    append_u16(header, static_cast<std::uint16_t>(seat.size()));
    header.insert(header.end(), seat.begin(), seat.end());
    append_u16(header, static_cast<std::uint16_t>(recipients.size()));

    for (const auto& r : recipients) {
        header.push_back(kKemMlKem768X25519);
        append_u16(header, static_cast<std::uint16_t>(r.bech32.size()));
        header.insert(header.end(), r.bech32.begin(), r.bech32.end());

        std::vector<std::uint8_t> ct_kem;
        SecretBytes ss_kem;
        if (!crypto::mlkem768_encaps(r.mlkem_ek.data(), r.mlkem_ek.size(), ct_kem, ss_kem)) {
            return Status::fail(ErrorCode::invalid_argument, "ML-KEM-768 encapsulation failed for recipient",
                                std::string(seat), "valid ML-KEM-768 ek", r.bech32);
        }

        SecretBytes e_sk(32);
        if (!crypto::random_bytes(e_sk.data(), 32)) {
            return Status::fail(ErrorCode::io_error, "CSPRNG failure generating X25519 ephemeral key");
        }
        std::uint8_t e_pk[32]{};
        SecretBytes ss_x(32);
        if (!crypto::x25519_public_key(e_sk.data(), e_pk) ||
            !crypto::x25519(e_sk.data(), r.x25519_pk.data(), ss_x.data())) {
            return Status::fail(ErrorCode::invalid_argument, "X25519 exchange rejected recipient key",
                                std::string(seat));
        }

        auto wrap_k = hybrid_wrap_key(ss_kem.data(), ss_x.data(), ct_kem.data(), e_pk, r.x25519_pk.data(), seat);
        std::uint8_t wrap_nonce[12]{};
        if (!crypto::random_bytes(wrap_nonce, sizeof(wrap_nonce))) {
            wipe_memory(wrap_k.data(), wrap_k.size());
            return Status::fail(ErrorCode::io_error, "CSPRNG failure generating wrap nonce");
        }
        // Bind seat and recipient string into wrap AAD
        std::vector<std::uint8_t> wrap_aad;
        wrap_aad.insert(wrap_aad.end(), seat.begin(), seat.end());
        wrap_aad.push_back(':');
        wrap_aad.insert(wrap_aad.end(), r.bech32.begin(), r.bech32.end());
        std::vector<std::uint8_t> wrapped_dek;
        if (!crypto::chacha20_poly1305_seal(wrap_k.data(), wrap_nonce, wrap_aad.data(), wrap_aad.size(),
                                            dek.data(), dek.size(), wrapped_dek)) {
            wipe_memory(wrap_k.data(), wrap_k.size());
            return Status::fail(ErrorCode::tampered_or_corrupt, "failed to seal wrapped DEK");
        }
        wipe_memory(wrap_k.data(), wrap_k.size());

        header.insert(header.end(), ct_kem.begin(), ct_kem.end()); // 1088 B
        header.insert(header.end(), e_pk, e_pk + 32);              // 32 B
        header.insert(header.end(), wrap_nonce, wrap_nonce + 12);  // 12 B
        append_u16(header, static_cast<std::uint16_t>(wrapped_dek.size()));
        header.insert(header.end(), wrapped_dek.begin(), wrapped_dek.end());
    }

    std::uint8_t payload_nonce[12]{};
    if (!crypto::random_bytes(payload_nonce, sizeof(payload_nonce))) {
        return Status::fail(ErrorCode::io_error, "CSPRNG failure generating payload nonce");
    }
    header.insert(header.end(), payload_nonce, payload_nonce + 12);

    // Full unencrypted header (magic..payload_nonce) serves as AAD for the payload ciphertext.
    std::vector<std::uint8_t> ct_and_tag;
    if (!crypto::chacha20_poly1305_seal(dek.data(), payload_nonce, header.data(), header.size(),
                                        pt.data(), pt.size(), ct_and_tag)) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "payload AEAD seal failed");
    }

    blob_out = std::move(header);
    append_u32(blob_out, static_cast<std::uint32_t>(ct_and_tag.size()));
    blob_out.insert(blob_out.end(), ct_and_tag.begin(), ct_and_tag.end());
    return Status::success();
}

namespace {

struct ParsedHeader {
    std::uint64_t generation = 0;
    std::string seat;
    struct RecSlot {
        std::string recipient;
        std::array<std::uint8_t, crypto::kMlKem768CtBytes> ct_kem{};
        std::array<std::uint8_t, 32> epk_x{};
        std::array<std::uint8_t, 12> wrap_nonce{};
        std::vector<std::uint8_t> wrapped_dek;
    };
    std::vector<RecSlot> slots;
    std::array<std::uint8_t, 12> payload_nonce{};
    std::size_t aad_end = 0;
    const std::uint8_t* ct_ptr = nullptr;
    std::size_t ct_len = 0;
};

Status parse_vault_v2(const std::vector<std::uint8_t>& blob, ParsedHeader& hdr) {
    if (blob.size() < kVaultMagic.size() + 32) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "vault envelope truncated or corrupt");
    }
    if (std::string_view(reinterpret_cast<const char*>(blob.data()), kVaultMagic.size()) != kVaultMagic) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "invalid vault envelope magic (expected NXVAULT2)");
    }
    const std::uint8_t* base = blob.data();
    const std::uint8_t* p = base + kVaultMagic.size();
    const std::uint8_t* end = base + blob.size();

    if (end - p < 4) return Status::fail(ErrorCode::tampered_or_corrupt, "vault header truncated");
    const std::uint8_t cipher = *p++;
    (void)*p++; // legacy tag
    std::uint16_t sym_bits = 0;
    if (!read_u16(p, end, sym_bits)) return Status::fail(ErrorCode::tampered_or_corrupt, "truncated symmetric bits");
    if (cipher != kCipherChaCha20Poly1305) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "unsupported AEAD cipher id");
    }
    if (sym_bits != 256) {
        return Status::fail(ErrorCode::weak_cipher_refused, "vault uses disallowed non-256-bit cipher");
    }
    if (!read_u64(p, end, hdr.generation)) return Status::fail(ErrorCode::tampered_or_corrupt, "truncated generation");

    std::uint16_t seat_len = 0;
    if (!read_u16(p, end, seat_len) || seat_len == 0 || end - p < seat_len) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "corrupt seat header");
    }
    hdr.seat.assign(reinterpret_cast<const char*>(p), seat_len);
    p += seat_len;
    if (!is_valid_seat_name(hdr.seat)) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "invalid seat identifier in vault envelope");
    }

    std::uint16_t rec_count = 0;
    if (!read_u16(p, end, rec_count) || rec_count == 0 || rec_count > kMaxRecipients) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "invalid recipient count in vault header");
    }
    std::vector<std::string> rec_strs;
    hdr.slots.reserve(rec_count);
    for (std::uint16_t i = 0; i < rec_count; ++i) {
        if (end - p < 3) return Status::fail(ErrorCode::tampered_or_corrupt, "truncated recipient slot");
        const std::uint8_t kem_id = *p++;
        if (kem_id != kKemMlKem768X25519) {
            return Status::fail(ErrorCode::classical_recipient_refused,
                                "non-post-quantum KEM id in vault header refused", hdr.seat);
        }
        std::uint16_t rlen = 0;
        if (!read_u16(p, end, rlen) || rlen == 0 || end - p < rlen) {
            return Status::fail(ErrorCode::tampered_or_corrupt, "truncated recipient string");
        }
        ParsedHeader::RecSlot slot;
        slot.recipient.assign(reinterpret_cast<const char*>(p), rlen);
        p += rlen;
        rec_strs.push_back(slot.recipient);

        if (end - p < static_cast<std::ptrdiff_t>(crypto::kMlKem768CtBytes + 32 + 12 + 2)) {
            return Status::fail(ErrorCode::tampered_or_corrupt, "truncated PQ KEM slot");
        }
        std::memcpy(slot.ct_kem.data(), p, crypto::kMlKem768CtBytes);
        p += crypto::kMlKem768CtBytes;
        std::memcpy(slot.epk_x.data(), p, 32);
        p += 32;
        std::memcpy(slot.wrap_nonce.data(), p, 12);
        p += 12;

        std::uint16_t wlen = 0;
        if (!read_u16(p, end, wlen) || wlen != crypto::kAeadKeyBytes + crypto::kTagBytes || end - p < wlen) {
            return Status::fail(ErrorCode::tampered_or_corrupt, "corrupt wrapped DEK length");
        }
        slot.wrapped_dek.assign(p, p + wlen);
        p += wlen;
        hdr.slots.push_back(std::move(slot));
    }

    Status vs = validate_pq_recipients(rec_strs, nullptr, hdr.seat);
    if (!vs.ok()) return vs;

    if (end - p < 12 + 4) return Status::fail(ErrorCode::tampered_or_corrupt, "truncated payload nonce/length");
    std::memcpy(hdr.payload_nonce.data(), p, 12);
    p += 12;
    hdr.aad_end = static_cast<std::size_t>(p - base);

    std::uint32_t ct_len = 0;
    if (!read_u32(p, end, ct_len) || ct_len < crypto::kTagBytes ||
        static_cast<std::size_t>(end - p) != ct_len) {
        return Status::fail(ErrorCode::tampered_or_corrupt, "vault payload length mismatch or truncated ciphertext");
    }
    hdr.ct_ptr = p;
    hdr.ct_len = ct_len;
    return Status::success();
}

} // namespace

Status inspect_vault_v2_header(const std::vector<std::uint8_t>& blob, std::string& seat_out,
                               std::uint64_t& generation_out, std::vector<std::string>& recipients_out) {
    ParsedHeader hdr;
    Status s = parse_vault_v2(blob, hdr);
    if (!s.ok()) return s;
    seat_out = hdr.seat;
    generation_out = hdr.generation;
    recipients_out.clear();
    for (const auto& sl : hdr.slots) recipients_out.push_back(sl.recipient);
    return Status::success();
}

Status open_vault_v2(const std::vector<std::uint8_t>& blob, std::string_view expected_seat,
                     const PqIdentity& identity, VaultPayload& out,
                     std::vector<std::string>* recipients_out) {
    ParsedHeader hdr;
    Status s = parse_vault_v2(blob, hdr);
    if (!s.ok()) return s;

    if (!expected_seat.empty() && hdr.seat != expected_seat) {
        return Status::fail(ErrorCode::seat_mismatch,
                            "vault envelope is sealed for seat '" + hdr.seat + "', not requested seat '" +
                                std::string(expected_seat) + "'",
                            std::string(expected_seat),
                            hdr.slots.empty() ? std::string{} : hdr.slots.front().recipient,
                            identity.pub.bech32,
                            "do not copy another seat's vault file; use seat '" + hdr.seat +
                                "' or initialize a vault for seat '" + std::string(expected_seat) + "'");
    }

    const ParsedHeader::RecSlot* matched = nullptr;
    std::string expected_list;
    for (std::size_t i = 0; i < hdr.slots.size(); ++i) {
        if (i > 0) expected_list += ",";
        expected_list += hdr.slots[i].recipient;
        if (hdr.slots[i].recipient == identity.pub.bech32) matched = &hdr.slots[i];
    }
    if (recipients_out) {
        recipients_out->clear();
        for (const auto& sl : hdr.slots) recipients_out->push_back(sl.recipient);
    }
    if (!matched) {
        return Status::fail(ErrorCode::seat_mismatch,
                            "presented PQ identity is not an authorized recipient of seat '" + hdr.seat + "'",
                            hdr.seat, expected_list, identity.pub.bech32,
                            "load the PQ private key matching " + expected_list + " for seat '" + hdr.seat +
                                "', or rekey seat '" + hdr.seat + "' using the recovery PQ identity");
    }

    SecretBytes ss_kem;
    if (!crypto::mlkem768_decaps(identity.mlkem_dk.data(), identity.mlkem_dk.size(),
                                 matched->ct_kem.data(), matched->ct_kem.size(), ss_kem)) {
        return Status::fail(ErrorCode::auth_failed, "ML-KEM-768 decapsulation failed", hdr.seat,
                            matched->recipient, identity.pub.bech32);
    }
    SecretBytes ss_x(32);
    if (!crypto::x25519(identity.x25519_sk.data(), matched->epk_x.data(), ss_x.data())) {
        return Status::fail(ErrorCode::auth_failed, "X25519 key agreement rejected", hdr.seat,
                            matched->recipient, identity.pub.bech32);
    }

    auto wrap_k = hybrid_wrap_key(ss_kem.data(), ss_x.data(), matched->ct_kem.data(), matched->epk_x.data(),
                                  identity.x25519_pk.data(), hdr.seat);
    std::vector<std::uint8_t> wrap_aad;
    wrap_aad.insert(wrap_aad.end(), hdr.seat.begin(), hdr.seat.end());
    wrap_aad.push_back(':');
    wrap_aad.insert(wrap_aad.end(), matched->recipient.begin(), matched->recipient.end());

    SecretBytes dek;
    if (!crypto::chacha20_poly1305_open(wrap_k.data(), matched->wrap_nonce.data(), wrap_aad.data(), wrap_aad.size(),
                                        matched->wrapped_dek.data(), matched->wrapped_dek.size(), dek) ||
        dek.size() != crypto::kAeadKeyBytes) {
        wipe_memory(wrap_k.data(), wrap_k.size());
        return Status::fail(ErrorCode::tampered_or_corrupt,
                            "wrapped DEK failed AEAD authentication (tampered ciphertext, wrong key, or wrong seat AAD)",
                            hdr.seat, matched->recipient, identity.pub.bech32,
                            "restore uncorrupted seat vault or rekey with recovery key");
    }
    wipe_memory(wrap_k.data(), wrap_k.size());

    SecretBytes pt;
    if (!crypto::chacha20_poly1305_open(dek.data(), hdr.payload_nonce.data(), blob.data(), hdr.aad_end,
                                        hdr.ct_ptr, hdr.ct_len, pt)) {
        return Status::fail(ErrorCode::tampered_or_corrupt,
                            "vault payload AEAD tag check failed (header, recipient list, or ciphertext was tampered)",
                            hdr.seat, matched->recipient, identity.pub.bech32,
                            "restore vault from verified backup or recovery identity");
    }
    if (!parse_payload(pt, out)) {
        out = VaultPayload{};
        return Status::fail(ErrorCode::tampered_or_corrupt, "corrupt decrypted vault payload encoding", hdr.seat);
    }
    return Status::success();
}

} // namespace nexus::app::vault
