// Standalone adversarial & ASan/UBSan tests for app/vault:
//   - Redactor / StreamRedactor: empty-needle / min_secret_len=0 underflow guard, encoding variants,
//     byte-by-byte chunk split non-leakage (exact secret, Bearer, structural key, PEM block), >16KiB token cap
//   - Vault v2 format & PQ policy: seat AAD binding, 128-bit refusal, truncations, bit flips, trailing bytes,
//     corrupt headers/identities, classical recipient refusal
//   - Compat decoders: malformed age v1, SOPS, and legacy KV bundles
#include "nexus/vault/compat.h"
#include "nexus/vault/crypto.h"
#include "nexus/vault/format.h"
#include "nexus/vault/redactor.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace vault_ns = nexus::app::vault;

int g_checks = 0;

void fail_check(const char* expr, int line) {
    std::fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, line, expr);
    std::exit(1);
}

#define CHECK(expr)                      \
    do {                                 \
        ++g_checks;                      \
        if (!(expr)) {                   \
            fail_check(#expr, __LINE__); \
        }                                \
    } while (0)

std::string stream_scrub_chunks(const vault_ns::Redactor& r, std::string_view input, std::size_t chunk_sz) {
    vault_ns::StreamRedactor sr(r);
    std::string out;
    for (std::size_t i = 0; i < input.size(); i += chunk_sz) {
        const std::size_t n = std::min(chunk_sz, input.size() - i);
        out += sr.feed(input.substr(i, n));
    }
    out += sr.finish();
    return out;
}

// 1. Redactor empty-needle / min_secret_len=0 guard & encoding variants.
void test_redactor_min_len_zero_and_variants() {
    vault_ns::RedactorConfig cfg{};
    cfg.min_secret_len = 0;
    vault_ns::Redactor r(cfg);
    // Must not insert empty needle or underflow in StreamRedactor::feed / max_holdback_len_with.
    r.add_secret_view("EMPTY", "");
    r.add_secret_view("", "secret_ignored");
    r.add_secret_view("API_TOKEN", "s3cr3t+val/with=chars");

    const std::string b64 = vault_ns::crypto::base64_encode("s3cr3t+val/with=chars", 21u, true);
    const std::string hex = vault_ns::crypto::hex_encode("s3cr3t+val/with=chars", 21u);
    const std::string msg = "raw=s3cr3t+val/with=chars b64=" + b64 + " hex=" + hex + " ok";
    const std::string scrubbed = r.scrub(msg);
    CHECK(scrubbed.find("s3cr3t") == std::string::npos);
    CHECK(scrubbed.find(b64) == std::string::npos);
    CHECK(scrubbed.find(hex) == std::string::npos);
    CHECK(scrubbed.find("<API_TOKEN>") != std::string::npos);

    // Stream with min_secret_len=0 and empty secret registered must work cleanly.
    const std::string streamed = stream_scrub_chunks(r, msg, 3u);
    CHECK(streamed.find("s3cr3t") == std::string::npos);
    CHECK(streamed.find(b64) == std::string::npos);
    CHECK(streamed.find(hex) == std::string::npos);
}

// 2. StreamRedactor arbitrary chunk splits (1B, 2B, 5B) & >16 KiB oversized token handling.
void test_stream_redactor_chunk_splits_and_huge_tokens() {
    vault_ns::Redactor r;
    const std::string secret = "SuperSecretToken_9876543210";
    r.add_secret_view("MY_KEY", secret);

    const std::string pem =
        "prefix -----BEGIN PRIVATE KEY-----\n"
        "MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQC7\n"
        "-----END PRIVATE KEY----- suffix";
    const std::string bearer = "Authorization: Bearer eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.dozjgNryP4J3jVmNHl0w5N_XgL0n3I9PlFUP0THsR8U end";
    const std::string combined = "before " + secret + " mid " + bearer + " " + pem;

    for (std::size_t chunk_sz : {std::size_t{1u}, std::size_t{2u}, std::size_t{5u}, std::size_t{13u}}) {
        const std::string out = stream_scrub_chunks(r, combined, chunk_sz);
        CHECK(out.find(secret) == std::string::npos);
        CHECK(out.find("MIIEvQIBADAN") == std::string::npos);
        CHECK(out.find("eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9") == std::string::npos);
        CHECK(out.find("before ") != std::string::npos);
        CHECK(out.find(" suffix") != std::string::npos);
    }

    // Oversized >16 KiB continuous token stream must be bounded and redacted, then recover after whitespace.
    {
        vault_ns::StreamRedactor sr(r);
        std::string huge_tok(20000u, 'A');
        std::string out;
        out += sr.feed("start ");
        out += sr.feed(huge_tok);
        out += sr.feed(" tail_clean");
        out += sr.finish();
        CHECK(out.find("[REDACTED:TOKEN]") != std::string::npos);
        CHECK(out.find("tail_clean") != std::string::npos);
        CHECK(out.find(std::string(2000u, 'A')) == std::string::npos);
    }
}

// 3. Vault v2 format, PQ policy, seat AAD binding, truncations, bit flips, and corrupt headers/identities.
void test_vault_v2_format_and_tamper_adversarial() {
    std::uint8_t seed1[64]{};
    std::uint8_t seed2[64]{};
    for (std::size_t i = 0; i < 64u; ++i) {
        seed1[i] = static_cast<std::uint8_t>(i + 1u);
        seed2[i] = static_cast<std::uint8_t>(i + 101u);
    }
    vault_ns::PqIdentity id1;
    vault_ns::PqIdentity id2;
    CHECK(vault_ns::identity_from_seed(seed1, id1).ok());
    CHECK(vault_ns::identity_from_seed(seed2, id2).ok());

    // PQ recipient validation: refuse classical keys, empty lists, duplicates.
    CHECK(!vault_ns::validate_pq_recipient("age1ql3z7hjy54pw3hyww5ayyfg7zqgvc7w3j2elw8zmrj2kg5sfn9aqmcac8p").ok());
    CHECK(!vault_ns::validate_pq_recipient("ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAI").ok());
    CHECK(!vault_ns::validate_pq_recipient("").ok());
    CHECK(!vault_ns::validate_pq_recipients({}).ok());
    CHECK(!vault_ns::validate_pq_recipients({id1.pub.bech32, id1.pub.bech32}).ok());
    CHECK(vault_ns::validate_pq_recipients({id1.pub.bech32}).ok());

    vault_ns::VaultPayload payload;
    payload.generation = 4u;
    payload.secrets.emplace("TOKEN", vault_ns::SecretBytes("super-secret-value"));

    // 128-bit symmetric key must be refused by PQ policy.
    std::vector<std::uint8_t> blob;
    CHECK(!vault_ns::seal_vault_v2("emma", {id1.pub}, payload, blob, 128u).ok());
    CHECK(vault_ns::seal_vault_v2("emma", {id1.pub}, payload, blob, 256u).ok());
    CHECK(!blob.empty());

    // Valid open succeeds.
    {
        vault_ns::VaultPayload dec;
        CHECK(vault_ns::open_vault_v2(blob, "emma", id1, dec).ok());
        CHECK(dec.generation == 4u);
        CHECK(dec.secrets.at("TOKEN").view_utf8() == "super-secret-value");
    }

    // Wrong seat AAD binding -> refused!
    {
        vault_ns::VaultPayload dec;
        CHECK(!vault_ns::open_vault_v2(blob, "rowan", id1, dec).ok());
    }

    // Wrong identity -> refused!
    {
        vault_ns::VaultPayload dec;
        CHECK(!vault_ns::open_vault_v2(blob, "emma", id2, dec).ok());
    }

    // Truncations (prefix slices) -> all refused cleanly.
    for (std::size_t cut : {std::size_t{0u}, std::size_t{4u}, std::size_t{16u}, std::size_t{64u}, blob.size() / 2u, blob.size() - 1u}) {
        std::vector<std::uint8_t> trunc(blob.begin(), blob.begin() + static_cast<std::ptrdiff_t>(cut));
        vault_ns::VaultPayload dec;
        CHECK(!vault_ns::open_vault_v2(trunc, "emma", id1, dec).ok());
        std::string seat;
        std::uint64_t gen = 0u;
        std::vector<std::string> recs;
        if (cut < 32u) {
            CHECK(!vault_ns::inspect_vault_v2_header(trunc, seat, gen, recs).ok());
        }
    }

    // Trailing garbage byte -> refused!
    {
        std::vector<std::uint8_t> trail = blob;
        trail.push_back(static_cast<std::uint8_t>(0x00u));
        vault_ns::VaultPayload dec;
        CHECK(!vault_ns::open_vault_v2(trail, "emma", id1, dec).ok());
    }

    // Bit-flip tamper in header and ciphertext -> refused!
    for (std::size_t pos : {std::size_t{0u}, std::size_t{10u}, blob.size() - 1u, blob.size() - 10u}) {
        std::vector<std::uint8_t> tampered = blob;
        tampered[pos] ^= 0xFFu;
        vault_ns::VaultPayload dec;
        CHECK(!vault_ns::open_vault_v2(tampered, "emma", id1, dec).ok());
    }

    // Private identity decode adversarial inputs.
    {
        vault_ns::PqIdentity bad;
        CHECK(!vault_ns::decode_private_identity("", bad).ok());
        CHECK(!vault_ns::decode_private_identity("NXKEY-SECRET-V2:not_base64!!!\n", bad).ok());
        std::string valid_id = vault_ns::encode_private_identity(id1);
        CHECK(vault_ns::decode_private_identity(valid_id, bad).ok());
        valid_id[valid_id.size() / 2u] ^= 0x01;
        CHECK(!vault_ns::decode_private_identity(valid_id, bad).ok());
    }
}

// 4. Legacy compat decoders adversarial inputs.
void test_compat_decoders_adversarial() {
    vault_ns::SecretBytes pt;
    CHECK(!vault_ns::compat::decrypt_age_v1_classic("", "", pt).ok());
    CHECK(!vault_ns::compat::decrypt_age_v1_classic("age-encryption.org/v1\n-> X25519 AAAA\n", "AGE-SECRET-KEY-1INVALID", pt).ok());

    std::map<std::string, vault_ns::SecretBytes> entries;
    CHECK(!vault_ns::compat::import_sops_classic("", "", entries).ok());
    CHECK(!vault_ns::compat::import_sops_classic("foo: ENC[AES256_GCM,data:!!!,iv:!!!,tag:!!!,type:str]\n", "AGE-SECRET-KEY-1INVALID", entries).ok());

    CHECK(!vault_ns::compat::parse_legacy_kv_bundle("", entries).ok());
    CHECK(!vault_ns::compat::parse_legacy_kv_bundle("{broken json", entries).ok());
    CHECK(vault_ns::compat::parse_legacy_kv_bundle("{\"VALID_KEY\": \"abc123\"}", entries).ok());
    CHECK(entries.count("VALID_KEY") == 1u);
}

}  // namespace

int main() {
    test_redactor_min_len_zero_and_variants();
    test_stream_redactor_chunk_splits_and_huge_tokens();
    test_vault_v2_format_and_tamper_adversarial();
    test_compat_decoders_adversarial();
    std::printf("app_vault_adversarial_test: PASS (%d checks)\n", g_checks);
    return 0;
}
