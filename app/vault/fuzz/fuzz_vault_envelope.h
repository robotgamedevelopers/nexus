#pragma once

#include "nexus/vault/format.h"
#include "nexus/vault/redactor.h"
#include "nexus/vault/types.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::vault::fuzz {

inline const PqIdentity& cached_fuzz_identity() {
    static const PqIdentity id = []() {
        PqIdentity out;
        std::uint8_t seed[64]{};
        for (std::size_t i = 0; i < 64; ++i) seed[i] = static_cast<std::uint8_t>(i * 7 + 3);
        const Status st = identity_from_seed(seed, out, "nxpq");
        (void)st;
        return out;
    }();
    return id;
}

inline const std::vector<std::uint8_t>& sample_sealed_blob() {
    static const std::vector<std::uint8_t> blob = []() {
        std::vector<std::uint8_t> out;
        VaultPayload vp;
        vp.generation = 7;
        vp.secrets.emplace("API_TOKEN", SecretBytes("sk-ant-api03-samplefuzzsecret123456"));
        vp.key_seeds.emplace("sign", SecretBytes(std::vector<std::uint8_t>(64, 0x42)));
        const std::vector<PqPublicKey> recips = {cached_fuzz_identity().pub};
        const Status st = seal_vault_v2("emma", recips, vp, out, 256);
        (void)st;
        return out;
    }();
    return blob;
}

inline void fuzz_vault_envelope_one(const std::uint8_t* data, std::size_t size) {
    if (size == 0 || size > 65536) return;
    const std::uint8_t mode = data[0] % 4;

    if (mode == 0) {
        // Mode 0: Untrusted NXVAULT2 binary envelope parser + decryption refusal paths.
        std::vector<std::uint8_t> blob(data + 1, data + size);
        std::string seat;
        std::uint64_t gen = 0;
        std::vector<std::string> recips;
        (void)inspect_vault_v2_header(blob, seat, gen, recips);
        VaultPayload out;
        std::vector<std::string> got_recips;
        (void)open_vault_v2(blob, "emma", cached_fuzz_identity(), out, &got_recips);
        return;
    }

    if (mode == 1) {
        // Mode 1: Mutated valid NXVAULT2 envelope -> header + AAD + ChaCha20Poly1305 verification.
        std::vector<std::uint8_t> blob = sample_sealed_blob();
        for (std::size_t i = 1; i + 2 < size && i < 64; i += 3) {
            if (!blob.empty()) {
                const std::size_t idx = (static_cast<std::size_t>(data[i]) * 13u + data[i + 1]) % blob.size();
                blob[idx] ^= data[i + 2];
            }
        }
        if ((data[0] & 8u) != 0 && size > 3 && !blob.empty()) {
            const std::size_t cut = (static_cast<std::size_t>(data[1]) | (static_cast<std::size_t>(data[2]) << 8)) % (blob.size() + 1);
            blob.resize(cut);
        }
        std::string seat;
        std::uint64_t gen = 0;
        std::vector<std::string> recips;
        (void)inspect_vault_v2_header(blob, seat, gen, recips);
        VaultPayload out;
        (void)open_vault_v2(blob, "emma", cached_fuzz_identity(), out);
        return;
    }

    if (mode == 2) {
        // Mode 2: PQ recipient key parsing, private key identity decode & classical-recipient refusal.
        const std::string_view sv(reinterpret_cast<const char*>(data + 1), size - 1);
        PqPublicKey pk;
        (void)validate_pq_recipient(sv, &pk, "emma");
        PqIdentity pid;
        (void)decode_private_identity(sv, pid);
        (void)is_valid_secret_name(sv);
        (void)is_valid_seat_name(sv);
        return;
    }

    // Mode 3: Redactor & StreamRedactor parity on cached rules + fuzz dynamic secrets + chunk splits.
    static const Redactor& kCachedRedactor = []() -> const Redactor& {
        static Redactor r;
        r.add_secret_view("STATIC_SEC", "super-secret-vault-fuzz-token-01");
        return r;
    }();
    Redactor dynamic_red;
    const bool use_dynamic = ((data[0] & 4u) != 0) && size >= 10;
    if (use_dynamic) {
        const std::size_t slen = 6 + (data[1] % 16);
        if (2 + slen <= size) {
            dynamic_red.add_secret_view("FUZZ_SEC", std::string_view(reinterpret_cast<const char*>(data + 2), slen));
        }
    }
    const Redactor& red = use_dynamic ? dynamic_red : kCachedRedactor;
    const std::string_view text(reinterpret_cast<const char*>(data + 1), size - 1);
    const std::string one_shot = red.scrub(text);
    RedactScratch sc;
    std::string reused;
    red.scrub_into(text, sc, reused);
    if (one_shot != reused) std::abort();

    StreamRedactor stream(red);
    std::string streamed;
    const std::size_t step = (text.size() > 256) ? std::max<std::size_t>(text.size() / 16u, (data[1 % size] % 32u) + 32u) : ((data[1 % size] % 17u) + 1u);
    for (std::size_t off = 0; off < text.size(); off += step) {
        const std::size_t len = (off + step <= text.size()) ? step : (text.size() - off);
        streamed += stream.feed(text.substr(off, len));
    }
    streamed += stream.finish();
    if (streamed != one_shot) std::abort();  // cut anywhere, a stream gives what the whole text gives
}

} // namespace nexus::app::vault::fuzz
