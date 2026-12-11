#include "check.h"
#include "nexus/vault/cli.h"
#include "nexus/vault/crypto.h"
#include "nexus/vault/format.h"
#include "nexus/vault/fs.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif
#include <sstream>
#include <string>
#include <vector>

namespace fs_std = std::filesystem;
using namespace nexus::app::vault;

namespace {

struct RunResult {
    int rc = -1;
    std::string out;
    std::string err;
};

RunResult run_cli(const std::vector<std::string>& args,
                  const std::string& stdin_text = {},
                  const CliOptions& opts = {}) {
    std::istringstream in(stdin_text);
    std::ostringstream out;
    std::ostringstream err;
    CliIo io{&in, &out, &err};
    const int rc = run_vault_cli(args, io, opts);
    return RunResult{rc, out.str(), err.str()};
}

std::string trim_newline(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

std::array<std::uint8_t, 64> make_seed(std::uint8_t tag) {
    std::array<std::uint8_t, 64> seed{};
    for (std::size_t i = 0; i < seed.size(); ++i) {
        seed[i] = static_cast<std::uint8_t>((tag * 37u + i * 13u + 7u) & 0xFFu);
    }
    return seed;
}

// Deterministic classic age v1 payload builder for offline import-age / import-sops tests (zero external binaries).
std::string build_classic_age_v1(const std::uint8_t recipient_pk[32],
                                 const std::uint8_t file_key[16],
                                 const std::uint8_t e_sk[32],
                                 const std::uint8_t nonce16[16],
                                 const void* plaintext,
                                 std::size_t plaintext_len) {
    std::uint8_t epk[32]{}, ss[32]{}, wk[32]{};
    CHECK(crypto::x25519_public_key(e_sk, epk));
    CHECK(crypto::x25519(e_sk, recipient_pk, ss));
    std::uint8_t salt[64]{};
    std::memcpy(salt, epk, 32);
    std::memcpy(salt + 32, recipient_pk, 32);
    const std::string xinfo = "age-encryption.org/v1/X25519";
    CHECK(crypto::hkdf_sha256(salt, 64, ss, 32, xinfo.data(), xinfo.size(), wk, 32));

    std::uint8_t znonce[12]{};
    std::vector<std::uint8_t> fk_wrap;
    CHECK(crypto::chacha20_poly1305_seal(wk, znonce, nullptr, 0, file_key, 16, fk_wrap));

    std::string age_hdr = "age-encryption.org/v1\n-> X25519 " + crypto::base64_encode(epk, 32, false) + "\n" +
                          crypto::base64_encode(fk_wrap.data(), fk_wrap.size(), false) + "\n---";
    const std::string hinfo = "header";
    std::uint8_t hmk[32]{};
    CHECK(crypto::hkdf_sha256(nullptr, 0, file_key, 16, hinfo.data(), hinfo.size(), hmk, 32));
    const auto mac = crypto::hmac_sha256(hmk, 32, age_hdr.data(), age_hdr.size());
    std::string age_doc = age_hdr + " " + crypto::base64_encode(mac.data(), 32, false) + "\n";

    std::uint8_t stream_key[32]{};
    const std::string pinfo = "payload";
    CHECK(crypto::hkdf_sha256(nonce16, 16, file_key, 16, pinfo.data(), pinfo.size(), stream_key, 32));
    std::uint8_t s_nonce[12]{};
    s_nonce[11] = 1;
    std::vector<std::uint8_t> payload_ct;
    CHECK(crypto::chacha20_poly1305_seal(stream_key, s_nonce, nullptr, 0, plaintext, plaintext_len, payload_ct));
    age_doc.append(reinterpret_cast<const char*>(nonce16), 16);
    age_doc.append(reinterpret_cast<const char*>(payload_ct.data()), payload_ct.size());
    return age_doc;
}

} // namespace

int main() {
    const fs_std::path work = fs_std::current_path() / "vault_cli_test_work";
    std::error_code ec;
    fs_std::remove_all(work, ec);
    CHECK_OK(fs::ensure_private_dir(work.string()));

    // 1. Usage / help / unknown command
    {
        const auto h = run_cli({"help"});
        CHECK(h.rc == 0);
        CHECK(h.out.find("keygen") != std::string::npos);
        CHECK(h.out.find("import-sops") != std::string::npos);

        const auto empty = run_cli({});
        CHECK(empty.rc == 2);

        const auto bad = run_cli({"nope"});
        CHECK(bad.rc == 2);
        CHECK(bad.err.find("unknown command") != std::string::npos);
    }

    // 2. keygen: PQ-only generation (-o and -y), age1pq HRP, and classical refusals
    const std::string key_a = (work / "seat-a.nxkey").string();
    const std::string key_b = (work / "seat-b.nxkey").string();
    const std::string key_rec = (work / "recovery.nxkey").string();
    const std::string key_agepq = (work / "seat-agepq.nxkey").string();

    CliOptions opt_a{make_seed(1)};
    CliOptions opt_b{make_seed(2)};
    CliOptions opt_rec{make_seed(3)};
    CliOptions opt_agepq{make_seed(4)};

    const auto kg_a = run_cli({"keygen", "-o", key_a}, {}, opt_a);
    CHECK(kg_a.rc == 0);
    CHECK(kg_a.out.rfind("Public key: nxpq1", 0) == 0);
    CHECK(kg_a.out.find("SECRET") == std::string::npos);

    const auto pub_a_res = run_cli({"keygen", "-y", key_a});
    CHECK(pub_a_res.rc == 0);
    const std::string pub_a = trim_newline(pub_a_res.out);
    CHECK(pub_a.rfind("nxpq1", 0) == 0);
    CHECK(kg_a.out == "Public key: " + pub_a + "\n");

    const auto kg_b = run_cli({"keygen", "-o", key_b}, {}, opt_b);
    CHECK(kg_b.rc == 0);
    const std::string pub_b = trim_newline(run_cli({"keygen", "-y", key_b}).out);
    CHECK(pub_b.rfind("nxpq1", 0) == 0);
    CHECK(pub_b != pub_a);

    const auto kg_rec = run_cli({"keygen", "-o", key_rec}, {}, opt_rec);
    CHECK(kg_rec.rc == 0);
    const std::string pub_rec = trim_newline(run_cli({"keygen", "-y", key_rec}).out);
    CHECK(pub_rec.rfind("nxpq1", 0) == 0);

    const auto kg_agepq = run_cli({"keygen", "--hrp", "age1pq", "-o", key_agepq}, {}, opt_agepq);
    CHECK(kg_agepq.rc == 0);
    CHECK(kg_agepq.out.rfind("Public key: age1pq1", 0) == 0);

    // Classical key generation must be refused loudly
    {
        const auto r1 = run_cli({"keygen", "-pq=false", "-o", (work / "nope.key").string()});
        CHECK(r1.rc == 2);
        CHECK(r1.err.find("classical_recipient_refused") != std::string::npos);

        const auto r2 = run_cli({"keygen", "--classical"});
        CHECK(r2.rc == 2);
        CHECK(r2.err.find("classical_recipient_refused") != std::string::npos);

        const auto r3 = run_cli({"keygen", "--hrp", "age"});
        CHECK(r3.rc == 2);
        CHECK(r3.err.find("classical_recipient_refused") != std::string::npos);
    }

    // 3. seal / inspect / unseal (multi-recipient PQ, stdin input, formats, seat AAD, refusals)
    const std::string vault_a = (work / "seat-a.nv2").string();
    const std::string kv_input = "API_TOKEN=tok_abc_123\nBUS_PASS=bus_xyz_789\n";
    {
        const auto s = run_cli(
            {"seal", "--seat", "seat-a", "--recipient", pub_a + "," + pub_rec, "--out", vault_a},
            kv_input);
        CHECK(s.rc == 0);
        CHECK(s.out == "SEAL OK seat=seat-a entries=2 recipients=2\n");
        CHECK(s.out.find("tok_abc_123") == std::string::npos);
        CHECK(s.out.find("bus_xyz_789") == std::string::npos);
    }

    // inspect without private key
    {
        const auto ins = run_cli({"inspect", "--in", vault_a});
        CHECK(ins.rc == 0);
        CHECK(ins.out.find("seat=seat-a\n") != std::string::npos);
        CHECK(ins.out.find("generation=1\n") != std::string::npos);
        CHECK(ins.out.find("recipient=" + pub_a + "\n") != std::string::npos);
        CHECK(ins.out.find("recipient=" + pub_rec + "\n") != std::string::npos);
    }

    // unseal formats: names (default), kv (--only), json, recovery key, wrong seat, wrong key
    {
        const auto u_names = run_cli({"unseal", "--seat", "seat-a", "--key", key_a, "--in", vault_a});
        CHECK(u_names.rc == 0);
        CHECK(u_names.out == "API_TOKEN\nBUS_PASS\n");

        const auto u_only = run_cli(
            {"unseal", "--seat", "seat-a", "--key", key_a, "--in", vault_a, "--only", "API_TOKEN", "--format", "kv"});
        CHECK(u_only.rc == 0);
        CHECK(u_only.out == "API_TOKEN=tok_abc_123\n");

        const auto u_json = run_cli(
            {"unseal", "--seat", "seat-a", "--key", key_rec, "--in", vault_a, "--format", "json"});
        CHECK(u_json.rc == 0);
        CHECK(u_json.out == "{\"API_TOKEN\":\"tok_abc_123\",\"BUS_PASS\":\"bus_xyz_789\"}\n");

        const auto u_missing = run_cli(
            {"unseal", "--seat", "seat-a", "--key", key_a, "--in", vault_a, "--only", "NO_SUCH_KEY"});
        CHECK(u_missing.rc == 1);
        CHECK(u_missing.err.find("secret_not_found") != std::string::npos);

        const auto u_wrong_seat = run_cli({"unseal", "--seat", "seat-b", "--key", key_a, "--in", vault_a});
        CHECK(u_wrong_seat.rc == 1);
        CHECK(u_wrong_seat.err.find("seat_mismatch") != std::string::npos);

        const auto u_wrong_key = run_cli({"unseal", "--seat", "seat-a", "--key", key_b, "--in", vault_a});
        CHECK(u_wrong_key.rc == 1);
        CHECK(u_wrong_key.err.find("seat_mismatch") != std::string::npos);
    }

    // Classical and mixed recipients must be refused on seal
    const std::string classic_pub = "age1ql3z7hjy54pw3hyww5ayyfg7zqgvc7w3j2elw8zmrj2kg5sfn9aqmcac8p";
    {
        const std::string bad_out = (work / "should-not-exist.nv2").string();
        const auto r_cl = run_cli({"seal", "--seat", "seat-a", "--recipient", classic_pub, "--out", bad_out}, kv_input);
        CHECK(r_cl.rc == 1);
        CHECK(r_cl.err.find("classical_recipient_refused") != std::string::npos);
        CHECK(!fs_std::exists(bad_out));

        const auto r_mix = run_cli(
            {"seal", "--seat", "seat-a", "--recipient", pub_a + "," + classic_pub, "--out", bad_out}, kv_input);
        CHECK(r_mix.rc == 1);
        CHECK(r_mix.err.find("mixed_recipients_refused") != std::string::npos);
        CHECK(!fs_std::exists(bad_out));
    }

    // 4. rekey: rotate seat-a vault from key_a to key_b into a fresh --out file, refuse in-place/existing/classical
    {
        const std::string vault_a_rekeyed = (work / "seat-a.rekeyed.nv2").string();

        // Missing --out fails closed with usage error.
        const auto no_out = run_cli(
            {"rekey", "--seat", "seat-a", "--key", key_a, "--in", vault_a, "--recipient", pub_b});
        CHECK(no_out.rc == 2);

        // In-place rekey (--in X --out X) is refused fail-closed.
        const auto inplace_rk = run_cli(
            {"rekey", "--seat", "seat-a", "--key", key_a, "--in", vault_a, "--out", vault_a, "--recipient", pub_b});
        CHECK(inplace_rk.rc == 1);
        CHECK(inplace_rk.err.find("in-place") != std::string::npos);

        const auto bad_rk = run_cli(
            {"rekey", "--seat", "seat-a", "--key", key_a, "--in", vault_a, "--out", vault_a_rekeyed,
             "--recipient", classic_pub});
        CHECK(bad_rk.rc == 1);
        CHECK(bad_rk.err.find("classical_recipient_refused") != std::string::npos);
        CHECK(!fs_std::exists(vault_a_rekeyed));

        const auto rk = run_cli(
            {"rekey", "--seat", "seat-a", "--key", key_a, "--in", vault_a, "--out", vault_a_rekeyed,
             "--recipient", pub_b});
        CHECK(rk.rc == 0);
        CHECK(rk.out == "REKEY OK seat=seat-a generation=2 recipients=1\n");
#if !defined(_WIN32)
        struct stat out_st {};
        CHECK(::stat(vault_a_rekeyed.c_str(), &out_st) == 0);
        CHECK((out_st.st_mode & 0777) == 0600);
#endif

        // Rekey to an ALREADY-EXISTING --out file MUST fail closed without modifying existing bytes!
        {
            const std::string sentinel = "DO-NOT-CLOBBER-EXISTING-FILE";
            const std::string existing_out = (work / "already-exists.nv2").string();
            CHECK_OK(fs::durable_replace(existing_out, sentinel.data(), sentinel.size()));
            const auto rk_exists = run_cli(
                {"rekey", "--seat", "seat-a", "--key", key_a, "--in", vault_a, "--out", existing_out,
                 "--recipient", pub_b});
            CHECK(rk_exists.rc == 1);
            CHECK(rk_exists.err.find("already exists") != std::string::npos);
            std::string after_bytes;
            {
                std::ifstream ifs(existing_out, std::ios::binary);
                after_bytes.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            }
            CHECK(after_bytes == sentinel);
        }

        const auto ins2 = run_cli({"inspect", "--in", vault_a_rekeyed});
        CHECK(ins2.rc == 0);
        CHECK(ins2.out.find("generation=2\n") != std::string::npos);
        CHECK(ins2.out.find("recipient=" + pub_b + "\n") != std::string::npos);

        const auto old_fail = run_cli({"unseal", "--seat", "seat-a", "--key", key_a, "--in", vault_a_rekeyed});
        CHECK(old_fail.rc == 1);

        const auto new_ok = run_cli(
            {"unseal", "--seat", "seat-a", "--key", key_b, "--in", vault_a_rekeyed, "--only", "BUS_PASS",
             "--format", "kv"});
        CHECK(new_ok.rc == 0);
        CHECK(new_ok.out == "BUS_PASS=bus_xyz_789\n");
    }

    // 5. import-sops and import-age on deterministic classic age v1 + SOPS YAML fixtures
    {
        std::vector<std::uint8_t> cl_sk;
        CHECK(crypto::hex_decode("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", cl_sk));
        std::uint8_t cl_pk[32]{};
        CHECK(crypto::x25519_public_key(cl_sk.data(), cl_pk));
        const std::string age_sk_str = crypto::bech32_encode("age-secret-key-", cl_sk.data(), 32, false);

        const std::string age_key_file = (work / "legacy-classic.agekey").string();
        CHECK_OK(fs::durable_replace(age_key_file, age_sk_str.data(), age_sk_str.size()));

        const std::uint8_t file_key[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        const std::uint8_t e_sk[32] = {
            21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36,
            37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52,
        };
        const std::uint8_t nonce16[16] = {61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76};
        const std::uint8_t data_key[32] = {
            81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94, 95, 96,
            97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111, 112,
        };

        const std::string age_dk_doc = build_classic_age_v1(cl_pk, file_key, e_sk, nonce16, data_key, 32);
        const std::string leg_val = "migrated_sops_secret_value_001";
        std::uint8_t iv_val[32]{}, iv_mac[32]{};
        for (std::size_t i = 0; i < 32; ++i) {
            iv_val[i] = static_cast<std::uint8_t>(120u + i);
            iv_mac[i] = static_cast<std::uint8_t>(160u + i);
        }
        std::vector<std::uint8_t> ct_val, ct_mac;
        std::array<std::uint8_t, 16> tag_val{}, tag_mac{};
        const std::string aad_val = "LEGACY_PAT:";
        const std::string lm = "2026-12-11T00:00:00Z";
        CHECK(crypto::aes256_gcm_seal(data_key, iv_val, 32, aad_val.data(), aad_val.size(),
                                      leg_val.data(), leg_val.size(), ct_val, tag_val));
        const auto sha512_val = crypto::sha512(leg_val.data(), leg_val.size());
        std::string upper_sha = crypto::hex_encode(sha512_val.data(), 64);
        for (char& ch : upper_sha) {
            if (ch >= 'a' && ch <= 'f') ch = static_cast<char>(ch - 'a' + 'A');
        }
        CHECK(crypto::aes256_gcm_seal(data_key, iv_mac, 32, lm.data(), lm.size(),
                                      upper_sha.data(), upper_sha.size(), ct_mac, tag_mac));

        const std::string armored_age = crypto::base64_encode(age_dk_doc.data(), age_dk_doc.size(), true);
        const std::string sops_yaml =
            "LEGACY_PAT: ENC[AES256_GCM,data:" + crypto::base64_encode(ct_val.data(), ct_val.size()) +
            ",iv:" + crypto::base64_encode(iv_val, 32) + ",tag:" + crypto::base64_encode(tag_val.data(), 16) +
            ",type:str]\n"
            "sops:\n    age:\n        - enc: |\n            -----BEGIN AGE ENCRYPTED FILE-----\n            " +
            armored_age +
            "\n            -----END AGE ENCRYPTED FILE-----\n    lastmodified: \"" + lm +
            "\"\n    mac: ENC[AES256_GCM,data:" + crypto::base64_encode(ct_mac.data(), ct_mac.size()) +
            ",iv:" + crypto::base64_encode(iv_mac, 32) + ",tag:" + crypto::base64_encode(tag_mac.data(), 16) +
            ",type:str]\n";

        const std::string sops_file = (work / "legacy.sops.yaml").string();
        const std::string sops_out = (work / "migrated-sops.nv2").string();
        CHECK_OK(fs::durable_replace(sops_file, sops_yaml.data(), sops_yaml.size()));

        const auto imp = run_cli(
            {"import-sops", "--in", sops_file, "--age-key", age_key_file, "--seat", "seat-a",
             "--recipient", pub_a, "--out", sops_out});
        CHECK(imp.rc == 0);
        CHECK(imp.out == "IMPORT OK seat=seat-a entries=1 recipients=1\n");
        CHECK(imp.out.find(leg_val) == std::string::npos);

        const auto dec_sops = run_cli(
            {"unseal", "--seat", "seat-a", "--key", key_a, "--in", sops_out, "--only", "LEGACY_PAT", "--format", "kv"});
        CHECK(dec_sops.rc == 0);
        CHECK(dec_sops.out == "LEGACY_PAT=" + leg_val + "\n");

        // Tampered SOPS MAC must be refused loudly
        std::string bad_sops = sops_yaml;
        bad_sops[bad_sops.find("2026-12-11") + 9] = '2';
        const std::string bad_sops_file = (work / "tampered.sops.yaml").string();
        const std::string bad_sops_out = (work / "tampered-out.nv2").string();
        CHECK_OK(fs::durable_replace(bad_sops_file, bad_sops.data(), bad_sops.size()));
        const auto bad_imp = run_cli(
            {"import-sops", "--in", bad_sops_file, "--age-key", age_key_file, "--seat", "seat-a",
             "--recipient", pub_a, "--out", bad_sops_out});
        CHECK(bad_imp.rc == 1);
        CHECK(bad_imp.err.find("tampered_or_corrupt") != std::string::npos);
        CHECK(!fs_std::exists(bad_sops_out));

        // import-age on classic age v1 KV bundle
        const std::string age_kv = "LEGACY_AGE_SECRET=age_val_42\n";
        const std::string age_kv_doc =
            build_classic_age_v1(cl_pk, file_key, e_sk, nonce16, age_kv.data(), age_kv.size());
        const std::string age_kv_file = (work / "legacy-kv.age").string();
        const std::string age_kv_out = (work / "migrated-age.nv2").string();
        CHECK_OK(fs::durable_replace(age_kv_file, age_kv_doc.data(), age_kv_doc.size()));

        const auto imp_age = run_cli(
            {"import-age", "--in", age_kv_file, "--age-key", age_key_file, "--seat", "seat-a",
             "--recipient", pub_a, "--out", age_kv_out});
        CHECK(imp_age.rc == 0);
        CHECK(imp_age.out == "IMPORT OK seat=seat-a entries=1 recipients=1\n");
        CHECK(imp_age.out.find("age_val_42") == std::string::npos);

        const auto dec_age = run_cli(
            {"unseal", "--seat", "seat-a", "--key", key_a, "--in", age_kv_out, "--format", "kv"});
        CHECK(dec_age.rc == 0);
        CHECK(dec_age.out == "LEGACY_AGE_SECRET=age_val_42\n");
    }

    // Cold-review regressions (#1355):
    // 1. keygen -o must refuse to overwrite an existing key file (preserving original bytes).
    {
        const std::string existing_key = (work / "existing-key.nxkey").string();
        const std::string sentinel = "# existing key sentinel\n";
        CHECK_OK(fs::durable_replace(existing_key, sentinel.data(), sentinel.size()));
        const auto kg_overwrite = run_cli({"keygen", "-o", existing_key});
        CHECK(kg_overwrite.rc == 1);
        CHECK(kg_overwrite.err.find("refusing to overwrite") != std::string::npos);
        SecretBytes after;
        CHECK_OK(fs::secure_read_file(existing_key, 4096, after, false));
        CHECK(after.view_utf8() == sentinel);
    }

    // 2. seal --name / --value-file preserves multi-line PEM with '=' and ':' verbatim via unseal --format raw,
    //    --set preserves '=' and ':', and malformed KV input never echoes secret text to stderr.
    {
        const std::string pem_key = (work / "pem-seat.nxkey").string();
        const auto kg_p = run_cli({"keygen", "-o", pem_key});
        CHECK(kg_p.rc == 0);
        const std::string pub_p = kg_p.out.substr(std::string("Public key: ").size(),
                                                  kg_p.out.find('\n') - std::string("Public key: ").size());

        const std::string pem_body =
            "-----BEGIN OPENSSH PRIVATE KEY-----\n"
            "b3BlbnNzaC1rZXktdjEAAAAACmFlczI1Ni1jdHI=:\n"
            "line2=with:colons==\n"
            "-----END OPENSSH PRIVATE KEY-----\n";
        const std::string pem_in = (work / "input.pem").string();
        const std::string extra_in = (work / "extra.val").string();
        const std::string pem_nv2 = (work / "pem-vault.nv2").string();
        CHECK_OK(fs::durable_replace(pem_in, pem_body.data(), pem_body.size()));
        const std::string extra_val = "alpha=beta:gamma";
        CHECK_OK(fs::durable_replace(extra_in, extra_val.data(), extra_val.size()));

        const auto sl_pem = run_cli(
            {"seal", "--seat", "pem-seat", "--recipient", pub_p, "--name", "SSH_KEY", "--value-file", pem_in,
             "--name", "EXTRA_KV", "--value-file", extra_in, "--out", pem_nv2});
        CHECK(sl_pem.rc == 0);
        CHECK(sl_pem.out == "SEAL OK seat=pem-seat entries=2 recipients=1\n");

        // --set NAME=VALUE is removed (secrets on argv leak via ps/shell history).
        const auto no_set = run_cli(
            {"seal", "--seat", "pem-seat", "--recipient", pub_p, "--set", "EXTRA_KV=secret", "--out", pem_nv2});
        CHECK(no_set.rc == 2);
        CHECK(no_set.err.find("--value-file") != std::string::npos);

        // Legacy KV input containing a multi-line PEM marker must be refused cleanly pointing to --name/--value-file.
        const auto pem_kv = run_cli(
            {"seal", "--seat", "pem-seat", "--recipient", pub_p, "--out", (work / "pem-kv.nv2").string()},
            "SSH_KEY=" + pem_body);
        CHECK(pem_kv.rc == 1);
        CHECK(pem_kv.err.find("--value-file") != std::string::npos);

        // Standalone rekey must refuse live vault seat paths (inside seats/ OR sibling .lock).
        fs_std::create_directories(work / "seats", ec);
        const std::string live_seat = (work / "seats" / "pem-seat.nv2").string();
        fs_std::copy_file(pem_nv2, live_seat, fs_std::copy_options::overwrite_existing, ec);
        const auto rk_seats = run_cli(
            {"rekey", "--seat", "pem-seat", "--key", pem_key, "--in", live_seat,
             "--out", (work / "seats" / "pem-seat-new.nv2").string(), "--recipient", pub_p});
        CHECK(rk_seats.rc == 1);
        CHECK(rk_seats.err.find("refusing standalone rekey on live vault seat; use VaultStore::rekey_seat") !=
              std::string::npos);

        // Real SlotLock busy refusal on standalone rekey: held sibling .lock must fail closed!
        {
            const std::string locked_nv2 = (work / "locked-seat.nv2").string();
            const std::string locked_out = (work / "locked-seat-out.nv2").string();
            const std::string locked_lock = (work / "locked-seat.lock").string();
            fs_std::copy_file(pem_nv2, locked_nv2, fs_std::copy_options::overwrite_existing, ec);
            fs::SlotLock held_lock;
            CHECK_OK(fs::SlotLock::acquire(locked_lock, held_lock));
            const auto rk_lock = run_cli(
                {"rekey", "--seat", "pem-seat", "--key", pem_key, "--in", locked_nv2, "--out", locked_out,
                 "--recipient", pub_p});
            CHECK(rk_lock.rc == 1);
            CHECK(rk_lock.err.find("lock busy") != std::string::npos);
        }

#if !defined(_WIN32)
        // Symlinked directory pointing to a live seats/ dir (with NO .lock file yet!) MUST refuse rekey
        // without modifying the live seat file!
        {
            const fs_std::path live_root = work / "live_store";
            const fs_std::path live_seats = live_root / "seats";
            fs_std::create_directories(live_seats, ec);
            CHECK_OK(fs::durable_replace((live_root / "registry.nvmeta").string(), "v2", 2));
            const fs_std::path live_seat_file = live_seats / "pem-seat.nv2";
            fs_std::copy_file(pem_nv2, live_seat_file, fs_std::copy_options::overwrite_existing, ec);
            std::string before_bytes;
            {
                std::ifstream ifs(live_seat_file, std::ios::binary);
                before_bytes.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            }
            const fs_std::path sym_dir = work / "sneaky_dir";
            fs_std::create_directory_symlink(live_seats, sym_dir, ec);
            CHECK(!ec);
            const auto rk_sym = run_cli(
                {"rekey", "--seat", "pem-seat", "--key", pem_key, "--in", (sym_dir / "pem-seat.nv2").string(),
                 "--out", (sym_dir / "pem-seat-new.nv2").string(), "--recipient", pub_p});
            CHECK(rk_sym.rc == 1);
            CHECK(rk_sym.err.find("refusing standalone rekey on live vault seat; use VaultStore::rekey_seat") !=
                  std::string::npos);
            std::string after_bytes;
            {
                std::ifstream ifs(live_seat_file, std::ios::binary);
                after_bytes.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            }
            CHECK(before_bytes == after_bytes);
        }

        // Symlinked parent directory for --out (pointing to a normal non-seats dir) MUST be refused by O_NOFOLLOW!
        {
            const fs_std::path real_out_dir = work / "real_out_dir";
            fs_std::create_directories(real_out_dir, ec);
            const fs_std::path sym_out_dir = work / "sym_out_dir";
            fs_std::create_directory_symlink(real_out_dir, sym_out_dir, ec);
            CHECK(!ec);
            const auto rk_sym_parent = run_cli(
                {"rekey", "--seat", "pem-seat", "--key", pem_key, "--in", pem_nv2,
                 "--out", (sym_out_dir / "fresh.nv2").string(), "--recipient", pub_p});
            CHECK(rk_sym_parent.rc == 1);
            CHECK(rk_sym_parent.err.find("symlink") != std::string::npos);
            CHECK(!fs_std::exists(real_out_dir / "fresh.nv2"));
        }
#endif

        const auto un_pem = run_cli(
            {"unseal", "--seat", "pem-seat", "--key", pem_key, "--in", pem_nv2, "--only", "SSH_KEY", "--format", "raw"});
        CHECK(un_pem.rc == 0);
        CHECK(un_pem.out == pem_body);

        const auto un_kv = run_cli(
            {"unseal", "--seat", "pem-seat", "--key", pem_key, "--in", pem_nv2, "--only", "EXTRA_KV", "--format", "raw"});
        CHECK(un_kv.rc == 0);
        CHECK(un_kv.out == "alpha=beta:gamma");

        // Malformed KV input must fail without echoing secret bytes to stderr.
        const std::string bad_kv_out = (work / "bad-kv.nv2").string();
        const auto bad_kv = run_cli(
            {"seal", "--seat", "pem-seat", "--recipient", pub_p, "--out", bad_kv_out},
            "NOT_A_VALID_LINE_SUPER_SECRET_LEAK_CHECK_999\n");
        CHECK(bad_kv.rc == 1);
        CHECK(bad_kv.err.find("SUPER_SECRET_LEAK_CHECK_999") == std::string::npos);
        CHECK(bad_kv.err.find("secret contents omitted") != std::string::npos);
        const auto bad_kv2 = run_cli(
            {"seal", "--seat", "pem-seat", "--recipient", pub_p, "--out", bad_kv_out},
            "bad key SUPER_SECRET_LEAK_CHECK_999=val\n");
        CHECK(bad_kv2.rc == 1);
        CHECK(bad_kv2.err.find("SUPER_SECRET_LEAK_CHECK_999") == std::string::npos);
        CHECK(bad_kv2.err.find("secret contents omitted") != std::string::npos);
    }

    fs_std::remove_all(work, ec);
    return check::finish("vault_cli_test");
}
