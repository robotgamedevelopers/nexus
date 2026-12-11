#include "secrets_cli.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "nexus/vault/crypto.h"
#include "nexus/vault/format.h"
#include "nexus/vault/fs.h"

namespace fs = std::filesystem;
namespace sec = nexus::tools::secrets;
namespace vault = nexus::app::vault;

namespace {

int g_checks = 0;
int g_fails = 0;

void check_impl(bool ok, const char* expr, int line) {
    ++g_checks;
    if (!ok) {
        ++g_fails;
        std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

struct RunRes {
    int rc = 0;
    std::string out;
    std::string err;
};

RunRes run_with(const std::vector<std::string>& args,
                const std::string& stdin_text = {},
                const std::map<std::string, std::string>& env = {},
                sec::ExecRunner runner = nullptr) {
    std::istringstream in(stdin_text);
    std::ostringstream out, err;
    sec::CliContext ctx;
    ctx.in = &in;
    ctx.out = &out;
    ctx.err = &err;
    ctx.env = env;
    ctx.exec_runner = std::move(runner);
    RunRes r;
    r.rc = sec::run_cli(args, ctx);
    r.out = out.str();
    r.err = err.str();
    return r;
}

std::string b64_encode(const std::uint8_t* data, std::size_t len, bool pad) {
    static constexpr char kAlpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (std::size_t i = 0; i < len; i += 3) {
        const std::uint32_t b0 = data[i];
        const std::uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0u;
        const std::uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0u;
        const std::uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kAlpha[(triple >> 18) & 0x3Fu]);
        out.push_back(kAlpha[(triple >> 12) & 0x3Fu]);
        if (i + 1 < len) {
            out.push_back(kAlpha[(triple >> 6) & 0x3Fu]);
        } else if (pad) {
            out.push_back('=');
        }
        if (i + 2 < len) {
            out.push_back(kAlpha[triple & 0x3Fu]);
        } else if (pad) {
            out.push_back('=');
        }
    }
    return out;
}

// Constructs a real classic SOPS+age YAML document encrypted to a fresh X25519 age keypair
// so import_sops_classic is tested end-to-end without external binaries.
bool make_classic_sops_fixture(std::string& age_secret_key_out, std::string& sops_yaml_out,
                               const std::string& key_name, const std::string& secret_val) {
    std::uint8_t sk[32]{};
    std::uint8_t pk[32]{};
    if (!vault::crypto::random_bytes(sk, sizeof(sk))) return false;
    if (!vault::crypto::x25519_public_key(sk, pk)) return false;
    age_secret_key_out = vault::crypto::bech32_encode("age-secret-key-", sk, sizeof(sk), false);
    for (char& c : age_secret_key_out) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }

    // Generate 32-byte SOPS data key and encrypt it in age v1 X25519 format.
    std::uint8_t data_key[32]{};
    std::uint8_t file_key[16]{};
    std::uint8_t esk[32]{};
    std::uint8_t epk[32]{};
    if (!vault::crypto::random_bytes(data_key, sizeof(data_key)) ||
        !vault::crypto::random_bytes(file_key, sizeof(file_key)) ||
        !vault::crypto::random_bytes(esk, sizeof(esk))) {
        return false;
    }
    if (!vault::crypto::x25519_public_key(esk, epk)) return false;

    std::uint8_t ss[32]{};
    if (!vault::crypto::x25519(esk, pk, ss)) return false;
    std::uint8_t salt[64];
    std::memcpy(salt, epk, 32);
    std::memcpy(salt + 32, pk, 32);
    constexpr std::string_view kX25519Info = "age-encryption.org/v1/X25519";
    std::uint8_t wrap_key[32]{};
    if (!vault::crypto::hkdf_sha256(salt, 64, ss, 32, kX25519Info.data(), kX25519Info.size(), wrap_key, 32)) {
        return false;
    }
    std::uint8_t zero_nonce[12]{};
    std::vector<std::uint8_t> wrapped;
    if (!vault::crypto::chacha20_poly1305_seal(wrap_key, zero_nonce, nullptr, 0, file_key, 16, wrapped)) {
        return false;
    }

    std::string header = "age-encryption.org/v1\n-> X25519 " + b64_encode(epk, 32, false) + "\n" +
                         b64_encode(wrapped.data(), wrapped.size(), false) + "\n---";
    constexpr std::string_view kHdrInfo = "header";
    std::uint8_t hmac_key[32]{};
    if (!vault::crypto::hkdf_sha256(nullptr, 0, file_key, 16, kHdrInfo.data(), kHdrInfo.size(), hmac_key, 32)) {
        return false;
    }
    const auto mac = vault::crypto::hmac_sha256(hmac_key, 32, header.data(), header.size());
    std::string age_bin = header + " " + b64_encode(mac.data(), mac.size(), false) + "\n";

    std::uint8_t nonce16[16]{};
    if (!vault::crypto::random_bytes(nonce16, sizeof(nonce16))) return false;
    constexpr std::string_view kPayInfo = "payload";
    std::uint8_t stream_key[32]{};
    if (!vault::crypto::hkdf_sha256(nonce16, 16, file_key, 16, kPayInfo.data(), kPayInfo.size(), stream_key, 32)) {
        return false;
    }
    std::uint8_t chunk_nonce[12]{};
    chunk_nonce[11] = 1u;  // final chunk
    std::vector<std::uint8_t> ct_dk;
    if (!vault::crypto::chacha20_poly1305_seal(stream_key, chunk_nonce, nullptr, 0, data_key, 32, ct_dk)) {
        return false;
    }
    age_bin.append(reinterpret_cast<const char*>(nonce16), 16);
    age_bin.append(reinterpret_cast<const char*>(ct_dk.data()), ct_dk.size());

    const std::string armored_b64 = b64_encode(
        reinterpret_cast<const std::uint8_t*>(age_bin.data()), age_bin.size(), true);

    // Encrypt secret value with SOPS AES-256-GCM
    std::uint8_t iv[32]{};
    if (!vault::crypto::random_bytes(iv, sizeof(iv))) return false;
    const std::string aad = key_name + ":";
    std::vector<std::uint8_t> enc_val;
    std::array<std::uint8_t, 16> tag{};
    if (!vault::crypto::aes256_gcm_seal(data_key, iv, sizeof(iv), aad.data(), aad.size(),
                                        secret_val.data(), secret_val.size(), enc_val, tag)) {
        return false;
    }

    sops_yaml_out =
        key_name + ": ENC[AES256_GCM,data:" + b64_encode(enc_val.data(), enc_val.size(), true) +
        ",iv:" + b64_encode(iv, sizeof(iv), true) +
        ",tag:" + b64_encode(tag.data(), tag.size(), true) + ",type:str]\n"
        "sops:\n"
        "    age:\n"
        "        - enc: |\n"
        "            -----BEGIN AGE ENCRYPTED FILE-----\n"
        "            " + armored_b64 + "\n"
        "            -----END AGE ENCRYPTED FILE-----\n";
    return true;
}

}  // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / "nexus_tools_secrets_cpp_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    const std::string store_dir = (root / "store").string();
    const std::string pins_dir = (root / "pins").string();

    // 1. Help & per-verb -h
    {
        const RunRes r = run_with({"help"});
        CHECK(r.rc == sec::kExitOk);
        CHECK(r.out.find("nexus-secrets init") != std::string::npos);
        CHECK(r.out.find("nexus-secrets grant") != std::string::npos);
        CHECK(r.out.find("nexus-secrets registry") != std::string::npos);
        CHECK(r.out.find("nexus-secrets import") != std::string::npos);

        const RunRes eh = run_with({"exec", "-h"});
        CHECK(eh.rc == sec::kExitOk);
        CHECK(eh.out.find("nexus-secrets exec") != std::string::npos);
        CHECK(eh.out.find("nexus-secrets init") == std::string::npos);
    }

    // 2. Init refuses path traversal and classical age1... recovery keys; accepts PQ recovery key + writes pin
    vault::PqIdentity rec_id;
    CHECK(vault::generate_pq_identity(rec_id).ok());
    {
        const RunRes trav = run_with({"init", "--store", store_dir + "/../escape"});
        CHECK(trav.rc == sec::kExitRefused);
        CHECK(trav.err.find("SECRETS INIT REFUSED reason=no-store") != std::string::npos);

        const RunRes classic = run_with({
            "init", "--store", store_dir,
            "--recovery", "age1ql3z7hjy54pw3hyww5ayyfg7zqgvc7w3j2elw8zmrj2kg5sfn9aqmcac8p",
        });
        CHECK(classic.rc == sec::kExitRefused);
        CHECK(classic.err.find("SECRETS INIT REFUSED reason=recovery-key") != std::string::npos);

        fs::remove_all(store_dir, ec);
        const RunRes ok = run_with({
            "init", "--store", store_dir,
            "--recovery", rec_id.pub.bech32,
            "--pins", pins_dir,
        });
        CHECK(ok.rc == sec::kExitOk);
        CHECK(ok.out.find("SECRETS INIT OK store=") != std::string::npos);
        CHECK(fs::exists(fs::path(pins_dir) / "recovery.pub"));

        const RunRes dup = run_with({"init", "--store", store_dir});
        CHECK(dup.rc == sec::kExitRefused);
    }

    // 3. Seat add & seat list
    {
        const RunRes bad_rec = run_with({"seat", "add", "recovery", "--store", store_dir});
        CHECK(bad_rec.rc == sec::kExitRefused);

        const RunRes add_emma = run_with({"seat", "add", "emma", "--store", store_dir, "--admin"});
        CHECK(add_emma.rc == sec::kExitOk);
        CHECK(add_emma.out.find("SECRETS SEAT ADD OK seat=emma recipient=nxpq1") != std::string::npos);

        const RunRes add_worker = run_with({"seat", "add", "worker", "--store", store_dir});
        CHECK(add_worker.rc == sec::kExitOk);

        const RunRes list = run_with({"seat", "list", "--store", store_dir});
        CHECK(list.rc == sec::kExitOk);
        CHECK(list.out.find("emma ai=emma admin=yes recipient=nxpq1") != std::string::npos);
        CHECK(list.out.find("worker ai=worker admin=no recipient=nxpq1") != std::string::npos);
    }

    // 4. Set (Item 7: keeps LAST non-empty stdin line!) & names
    const std::string secret_a = "ghp_SUPER_SECRET_TOKEN_ALPHA_9876543210";
    const std::string secret_b = "sk_ant_SECOND_SECRET_BETA_1234567890";
    const std::string secret_pg = "pgpass_ULTRA_SECRET_DB_5544332211";
    {
        const RunRes blocked = run_with({"set", "NOVA_SECRETS_KEY", "--store", store_dir, "--as", "emma"}, "x\n");
        CHECK(blocked.rc == sec::kExitRefused);
        CHECK(blocked.err.find("SECRETS SET REFUSED reason=no-name") != std::string::npos);

        // Multi-line stdin: set MUST keep the LAST non-empty line (matching Go)!
        const RunRes set1 = run_with(
            {"set", "GH_TOKEN", "--store", store_dir, "--as", "emma"},
            "discarded_first_line\n\n" + secret_a + "\n\n");
        CHECK(set1.rc == sec::kExitOk);
        CHECK(set1.out.find("SECRETS SET OK as=emma name=GH_TOKEN") != std::string::npos);
        CHECK(set1.out.find(secret_a) == std::string::npos);
        CHECK(set1.err.find(secret_a) == std::string::npos);

        const RunRes set2 = run_with({"set", "API_KEY", "--store", store_dir, "--as", "emma"}, secret_b + "\r\n");
        CHECK(set2.rc == sec::kExitOk);

        const RunRes set3 = run_with({"set", "NOVA_PG_PASSWORD", "--store", store_dir, "--as", "emma"}, secret_pg + "\n");
        CHECK(set3.rc == sec::kExitOk);

        const RunRes names = run_with({"names", "--store", store_dir, "--as", "emma"});
        CHECK(names.rc == sec::kExitOk);
        CHECK(names.out.find("GH_TOKEN\n") != std::string::npos);
        CHECK(names.out.find("API_KEY\n") != std::string::npos);
        CHECK(names.out.find("NOVA_PG_PASSWORD\n") != std::string::npos);
        CHECK(names.out.find(secret_a) == std::string::npos);
        CHECK(names.out.find(secret_b) == std::string::npos);
    }

    // 5. Exec (Item 4: drops BOTH identityEnv AND unselected seat secret names from ambient env!)
    {
        sec::ExecInvocation seen;
        auto mock_runner = [&](const sec::ExecInvocation& inv) {
            seen = inv;
            return sec::ExecOutcome{42, {}, {}};
        };
        std::map<std::string, std::string> ambient = {
            {"PATH", "/usr/bin:/bin"},
            {"API_KEY", "AMBIENT_LEAK_OF_UNSELECTED_SEAT_SECRET"},
            {"NOVA_PG_PASSWORD", "AMBIENT_LEAK_OF_PG_PASSWORD"},
            {"NOVA_SECRETS_KEY", store_dir + "/keys/emma.nxkey"},
            {"NOVA_SECRETS_STORE", "/should/be/stripped"},
            {"NOVA_SECRETS_SEAT", "emma"},
            {"SOPS_AGE_KEY", "AGE-SECRET-KEY-SHOULD-BE-STRIPPED"},
            {"SOPS_AGE_KEY_FILE", "/should/be/stripped"},
            {"SOPS_KEYSERVICE", "unix:///should/be/stripped"},
        };
        const RunRes ex = run_with(
            {"exec", "--only", "GH_TOKEN", "--store", store_dir, "--as", "emma", "--", "/usr/bin/env", "arg1"},
            {}, ambient, mock_runner);
        CHECK(ex.rc == 42);
        CHECK(seen.child_env["GH_TOKEN"] == secret_a);  // also proves set kept LAST non-empty line!
        CHECK(seen.child_env.count("API_KEY") == 0u);   // unselected seat secret stripped from ambient!
        CHECK(seen.child_env.count("NOVA_PG_PASSWORD") == 0u);
        CHECK(seen.child_env["PATH"] == "/usr/bin:/bin");
        for (const auto& blocked : sec::identity_env_blocklist()) {
            CHECK(seen.child_env.count(blocked) == 0u);
        }
    }

    // 6. Item 5: Refusals NEVER echo argv values!
    {
        const std::string sentinel = "SECRET_ARGV_SENTINEL_NEVER_ECHO_999";
        const RunRes r_set = run_with({"set", "GH_TOKEN", sentinel, "--store", store_dir, "--as", "emma"}, "x\n");
        CHECK(r_set.rc == sec::kExitRefused);
        CHECK(r_set.out.find(sentinel) == std::string::npos);
        CHECK(r_set.err.find(sentinel) == std::string::npos);

        const RunRes r_exec = run_with({"exec", "--" + sentinel, "--only", "GH_TOKEN", "--store", store_dir, "--as", "emma", "--", "/bin/true"});
        CHECK(r_exec.rc == sec::kExitExecRefused);
        CHECK(r_exec.out.find(sentinel) == std::string::npos);
        CHECK(r_exec.err.find(sentinel) == std::string::npos);

        const RunRes r_verb = run_with({sentinel});
        CHECK(r_verb.rc == sec::kExitRefused);
        CHECK(r_verb.out.find(sentinel) == std::string::npos);
        CHECK(r_verb.err.find(sentinel) == std::string::npos);
    }

    // 7. Item 3: --key security checks (0644, hardlink, symlinked parent dir, symlinked key file ALL refused!)
#if !defined(_WIN32)
    {
        const std::string good_key = store_dir + "/keys/emma.nxkey";

        // 7a. 0644 permissions refused
        const fs::path bad_perm = root / "key_0644.nxkey";
        fs::copy_file(good_key, bad_perm, fs::copy_options::overwrite_existing, ec);
        CHECK(::chmod(bad_perm.c_str(), 0644) == 0);
        const RunRes r_perm = run_with({"names", "--store", store_dir, "--as", "emma", "--key", bad_perm.string()});
        CHECK(r_perm.rc == sec::kExitRefused);
        CHECK(r_perm.err.find("reason=no-key") != std::string::npos);

        // 7b. Hardlinked key file (st_nlink == 2) refused
        const fs::path hl_a = root / "key_hl_a.nxkey";
        const fs::path hl_b = root / "key_hl_b.nxkey";
        fs::copy_file(good_key, hl_a, fs::copy_options::overwrite_existing, ec);
        CHECK(::chmod(hl_a.c_str(), 0600) == 0);
        CHECK(::link(hl_a.c_str(), hl_b.c_str()) == 0);
        const RunRes r_hl = run_with({"names", "--store", store_dir, "--as", "emma", "--key", hl_a.string()});
        CHECK(r_hl.rc == sec::kExitRefused);
        CHECK(r_hl.err.find("reason=no-key") != std::string::npos);

        // 7c. Symlinked parent directory refused
        const fs::path real_dir = root / "real_keydir";
        const fs::path sym_dir = root / "sym_keydir";
        fs::create_directories(real_dir, ec);
        const fs::path in_real = real_dir / "emma.nxkey";
        fs::copy_file(good_key, in_real, fs::copy_options::overwrite_existing, ec);
        CHECK(::chmod(in_real.c_str(), 0600) == 0);
        CHECK(::symlink(real_dir.c_str(), sym_dir.c_str()) == 0);
        const RunRes r_symdir = run_with({"names", "--store", store_dir, "--as", "emma", "--key", (sym_dir / "emma.nxkey").string()});
        CHECK(r_symdir.rc == sec::kExitRefused);
        CHECK(r_symdir.err.find("reason=no-key") != std::string::npos);

        // 7d. Symlinked key file refused
        const fs::path sym_file = root / "sym_key.nxkey";
        CHECK(::symlink(in_real.c_str(), sym_file.c_str()) == 0);
        const RunRes r_symfile = run_with({"names", "--store", store_dir, "--as", "emma", "--key", sym_file.string()});
        CHECK(r_symfile.rc == sec::kExitRefused);
        CHECK(r_symfile.err.find("reason=no-key") != std::string::npos);

        // 7e. Valid 0600 regular key file in real dir accepted
        const RunRes r_ok = run_with({"names", "--store", store_dir, "--as", "emma", "--key", in_real.string()});
        CHECK(r_ok.rc == sec::kExitOk);
    }
#endif

    // 8. Item 6: mcp-call real JSON parser resists "action" substring smuggling + duplicate keys + malformed JSON
    {
        // Crafted payload with embedded "\"action\":\"seat_list\"" inside a string field BEFORE real top-level "action":"names"
        const RunRes smuggle = run_with(
            {"mcp-call", "--store", store_dir, "--as", "emma"},
            R"({"cwd":"{\"action\":\"seat_list\"}","action":"names"})");
        CHECK(smuggle.rc == sec::kExitOk);
        CHECK(smuggle.out.find("\"names\"") != std::string::npos);
        CHECK(smuggle.out.find("\"seats\"") == std::string::npos);

        // Duplicate top-level key rejected
        const RunRes dup_key = run_with(
            {"mcp-call", "--store", store_dir, "--as", "emma"},
            R"({"action":"seat_list","action":"names"})");
        CHECK(dup_key.rc == sec::kExitRefused);

        // Malformed JSON rejected
        const RunRes bad_json = run_with(
            {"mcp-call", "--store", store_dir, "--as", "emma"},
            R"({"action":"names")");
        CHECK(bad_json.rc == sec::kExitRefused);

        // mcp-call exec sets capture_output=true, strips ambient unselected secrets, and redacts stdout + stderr
        sec::ExecInvocation seen;
        auto leaky_runner = [&](const sec::ExecInvocation& inv) {
            seen = inv;
            return sec::ExecOutcome{0, "leaked=" + secret_a, "err=" + secret_a, 0, 0, false};
        };
        const RunRes me = run_with(
            {"mcp-call", "--store", store_dir, "--as", "emma"},
            R"({"command":["/bin/echo","{\"action\":\"seat_list\"}"],"only":["GH_TOKEN"],"action":"exec"})",
            {{"API_KEY", "AMBIENT_SECRET_MUST_BE_DROPPED"}}, leaky_runner);
        CHECK(me.rc == sec::kExitOk);
        CHECK(seen.capture_output == true);
        CHECK(seen.child_env.count("API_KEY") == 0u);
        CHECK(me.out.find(secret_a) == std::string::npos);
        CHECK(me.out.find("<GH_TOKEN>") != std::string::npos);
    }

    // 9. Item 7: grant & seat remove
    {
        // Self-grant refused
        const RunRes self_g = run_with({"grant", "GH_TOKEN", "--to", "emma", "--store", store_dir, "--as", "emma"});
        CHECK(self_g.rc == sec::kExitRefused);

        // Grant GH_TOKEN + NOVA_PG_PASSWORD from emma to worker with pins
        const RunRes gr = run_with({
            "grant", "GH_TOKEN,NOVA_PG_PASSWORD", "--to", "worker",
            "--store", store_dir, "--as", "emma", "--pins", pins_dir,
        });
        CHECK(gr.rc == sec::kExitOk);
        CHECK(gr.out.find("SECRETS GRANT OK from=emma to=worker count=2") != std::string::npos);

        // Worker sees granted secrets in names and can unwrap in exec
        const RunRes w_names = run_with({"names", "--store", store_dir, "--as", "worker"});
        CHECK(w_names.rc == sec::kExitOk);
        CHECK(w_names.out.find("GH_TOKEN\n") != std::string::npos);
        CHECK(w_names.out.find("NOVA_PG_PASSWORD\n") != std::string::npos);

        sec::ExecInvocation w_seen;
        const RunRes w_exec = run_with(
            {"exec", "--only", "GH_TOKEN", "--store", store_dir, "--as", "worker", "--", "/bin/true"},
            {}, {}, [&](const sec::ExecInvocation& inv) {
                w_seen = inv;
                return sec::ExecOutcome{0, {}, {}, 0, 0, false};
            });
        CHECK(w_exec.rc == sec::kExitOk);
        CHECK(w_seen.child_env["GH_TOKEN"] == secret_a);

        // seat remove refused while ledger exists
        const RunRes rm_blocked = run_with({"seat", "remove", "worker", "--store", store_dir, "--pins", pins_dir});
        CHECK(rm_blocked.rc == sec::kExitRefused);
    }

    // 10. Item 7: registry verb (CLI + mcp-call)
    {
        auto reg_runner = [&](const sec::ExecInvocation& inv) {
            CHECK(inv.capture_output == true);
            CHECK(inv.argv[0] == "nova-config");
            CHECK(inv.child_env.at("NOVA_PG_PASSWORD") == secret_pg);
            CHECK(inv.child_env.count("GH_TOKEN") == 0u);  // unselected secret stripped!
            return sec::ExecOutcome{0, "ok pw=" + secret_pg + "\n", "", 0, 0, false};
        };

        // Admin can run write verbs; password is redacted from output
        const RunRes reg_admin = run_with(
            {"registry", "--store", store_dir, "--as", "emma", "--", "machine", "set", "vision"},
            {}, {{"GH_TOKEN", "AMBIENT_DROP"}}, reg_runner);
        CHECK(reg_admin.rc == sec::kExitOk);
        CHECK(reg_admin.out.find(secret_pg) == std::string::npos);
        CHECK(reg_admin.out.find("<NOVA_PG_PASSWORD>") != std::string::npos);

        // Non-admin worker can run read-only verbs (via granted NOVA_PG_PASSWORD)
        const RunRes reg_ro = run_with(
            {"registry", "--store", store_dir, "--as", "worker", "--", "machine", "list"},
            {}, {}, reg_runner);
        CHECK(reg_ro.rc == sec::kExitOk);

        // Non-admin worker refused on write verbs
        const RunRes reg_rw = run_with(
            {"registry", "--store", store_dir, "--as", "worker", "--", "machine", "set", "vision"},
            {}, {}, reg_runner);
        CHECK(reg_rw.rc == sec::kExitRefused);

        // --pg / --actor flags and friend watch refused even for admin
        const RunRes reg_pg = run_with(
            {"registry", "--store", store_dir, "--as", "emma", "--", "machine", "list", "--pg=evil"},
            {}, {}, reg_runner);
        CHECK(reg_pg.rc == sec::kExitRefused);

        const RunRes reg_watch = run_with(
            {"registry", "--store", store_dir, "--as", "emma", "--", "friend", "watch"},
            {}, {}, reg_runner);
        CHECK(reg_watch.rc == sec::kExitRefused);

        // mcp-call registry action works and redacts
        const RunRes mcp_reg = run_with(
            {"mcp-call", "--store", store_dir, "--as", "emma"},
            R"({"action":"registry","args":["machine","list"]})",
            {}, reg_runner);
        CHECK(mcp_reg.rc == sec::kExitOk);
        CHECK(mcp_reg.out.find(secret_pg) == std::string::npos);
        CHECK(mcp_reg.out.find("<NOVA_PG_PASSWORD>") != std::string::npos);
    }

    // Now delete ledger and remove worker seat
    {
        fs::remove(fs::path(pins_dir) / "worker.ledger", ec);
        const RunRes rm_ok = run_with({"seat", "remove", "worker", "--store", store_dir, "--pins", pins_dir});
        CHECK(rm_ok.rc == sec::kExitOk);
        CHECK(rm_ok.out.find("SECRETS SEAT REMOVE OK seat=worker") != std::string::npos);

        const RunRes list_after = run_with({"seat", "list", "--store", store_dir});
        CHECK(list_after.rc == sec::kExitOk);
        CHECK(list_after.out.find("worker") == std::string::npos);
    }

    // 11. Item 8: import (classic SOPS+age, age1pq1 SOPS, and KV)
    {
        // 11a. Classic SOPS+age YAML import (pure C++ via app/vault compat::import_sops_classic)
        std::string age_sk, sops_yaml;
        CHECK(make_classic_sops_fixture(age_sk, sops_yaml, "IMPORTED_CLASSIC", "classic_val_123456"));
        const fs::path sops_path = root / "legacy.yaml";
        const fs::path age_key_path = root / "legacy_age.key";
        CHECK(vault::fs::durable_replace(sops_path.string(), sops_yaml.data(), sops_yaml.size()).ok());
        CHECK(vault::fs::durable_replace(age_key_path.string(), age_sk.data(), age_sk.size()).ok());
#if !defined(_WIN32)
        CHECK(::chmod(age_key_path.c_str(), 0600) == 0);
#endif
        const RunRes imp_classic = run_with({
            "import", "--from", sops_path.string(), "--age-key", age_key_path.string(),
            "--store", store_dir, "--as", "emma",
        });
        CHECK(imp_classic.rc == sec::kExitOk);
        CHECK(imp_classic.out.find("SECRETS IMPORT OK as=emma imported=1") != std::string::npos);

        // 11b. age1pq1 SOPS store import
        const std::string pq_sops_doc =
            "PQ_IMPORTED: ENC[AES256_GCM,data:abc,iv:def,tag:ghi,type:str]\n"
            "sops:\n  age:\n    - recipient: age1pq1examplepqrecipient\n";
        const std::string pq_age_key = "AGE-SECRET-KEY-PQ-1EXAMPLEKEYDATA\n";
        const fs::path pq_sops_path = root / "pq_store.yaml";
        const fs::path pq_key_path = root / "pq_age.key";
        CHECK(vault::fs::durable_replace(pq_sops_path.string(), pq_sops_doc.data(), pq_sops_doc.size()).ok());
        CHECK(vault::fs::durable_replace(pq_key_path.string(), pq_age_key.data(), pq_age_key.size()).ok());
#if !defined(_WIN32)
        CHECK(::chmod(pq_key_path.c_str(), 0600) == 0);
#endif
        auto mock_sops_pq = [&](const sec::ExecInvocation& inv) {
            CHECK(inv.argv.size() == 3u && inv.argv[0] == "sops" && inv.argv[1] == "-d");
            CHECK(inv.child_env.at("SOPS_AGE_KEY_FILE") == pq_key_path.string());
            return sec::ExecOutcome{0, "PQ_IMPORTED: pq_secret_val_7890\n", "", 0, 0, false};
        };
        const RunRes imp_pq = run_with({
            "import", "--from", pq_sops_path.string(), "--age-key", pq_key_path.string(),
            "--store", store_dir, "--as", "emma",
        }, {}, {}, mock_sops_pq);
        CHECK(imp_pq.rc == sec::kExitOk);
        CHECK(imp_pq.out.find("SECRETS IMPORT OK as=emma imported=1") != std::string::npos);

        const RunRes names_imp = run_with({"names", "--store", store_dir, "--as", "emma"});
        CHECK(names_imp.rc == sec::kExitOk);
        CHECK(names_imp.out.find("IMPORTED_CLASSIC\n") != std::string::npos);
        CHECK(names_imp.out.find("PQ_IMPORTED\n") != std::string::npos);
    }

    // 12. Rekey: re-seals seat to new PQ recipient and refuses classical key
    {
        vault::PqIdentity new_id;
        CHECK(vault::generate_pq_identity(new_id).ok());

        const RunRes bad_rk = run_with({
            "rekey", "--store", store_dir, "--as", "emma",
            "--new-pub", "age1ql3z7hjy54pw3hyww5ayyfg7zqgvc7w3j2elw8zmrj2kg5sfn9aqmcac8p",
        });
        CHECK(bad_rk.rc == sec::kExitRefused);

        const RunRes ok_rk = run_with({
            "rekey", "--store", store_dir, "--as", "emma",
            "--new-pub", new_id.pub.bech32,
        });
        CHECK(ok_rk.rc == sec::kExitOk);
        CHECK(ok_rk.out.find("SECRETS REKEY OK seat=emma") != std::string::npos);

        const std::string new_key_path = (root / "emma_new.nxkey").string();
        const std::string enc = vault::encode_private_identity(new_id);
        CHECK(vault::fs::durable_replace(new_key_path, enc.data(), enc.size()).ok());
#if !defined(_WIN32)
        CHECK(::chmod(new_key_path.c_str(), 0600) == 0);
#endif
        const RunRes names_after = run_with({
            "names", "--store", store_dir, "--as", "emma", "--key", new_key_path,
        });
        CHECK(names_after.rc == sec::kExitOk);
        CHECK(names_after.out.find("GH_TOKEN\n") != std::string::npos);
    }

    // 13. Go-vs-C++ parity: help <unknown>, bare seat, --flag=value, mcp-call strict JSON/cap/null/seat list
    {
        // help <valid> exits 0; help <unknown> exits 2
        const RunRes h_exec = run_with({"help", "exec"});
        CHECK(h_exec.rc == sec::kExitOk);
        CHECK(h_exec.out.find("nexus-secrets exec") != std::string::npos);

        const RunRes h_bad = run_with({"help", "bogus"});
        CHECK(h_bad.rc == sec::kExitRefused);

        // bare `seat` exits 2; `seat -h` exits 0
        const RunRes seat_bare = run_with({"seat"});
        CHECK(seat_bare.rc == sec::kExitRefused);
        const RunRes seat_help = run_with({"seat", "-h"});
        CHECK(seat_help.rc == sec::kExitOk);

        // --flag=value syntax works before `--` and does NOT split child flags after `--`
        const std::string new_key_path = (root / "emma_new.nxkey").string();
        const RunRes eq_names = run_with({
            "names", "--store=" + store_dir, "--as=emma", "--key=" + new_key_path,
        });
        CHECK(eq_names.rc == sec::kExitOk);
        CHECK(eq_names.out.find("GH_TOKEN\n") != std::string::npos);

        std::vector<std::string> seen_argv;
        const RunRes eq_exec = run_with(
            {"exec", "--only=GH_TOKEN", "--store=" + store_dir, "--as=emma", "--key=" + new_key_path,
             "--", "/bin/echo", "--keep=together"},
            {}, {},
            [&](const sec::ExecInvocation& inv) {
                seen_argv = inv.argv;
                sec::ExecOutcome o;
                o.exit_code = 0;
                return o;
            });
        CHECK(eq_exec.rc == sec::kExitOk);
        CHECK(seen_argv.size() == 2 && seen_argv[1] == "--keep=together");

        // mcp-call accepts "seat list" (space) alongside "seat_list"
        const RunRes mcp_sl = run_with(
            {"mcp-call", "--store=" + store_dir, "--as=emma", "--key=" + new_key_path},
            "{\"action\":\"seat list\"}");
        CHECK(mcp_sl.rc == sec::kExitOk);
        CHECK(mcp_sl.out.find("\"emma\"") != std::string::npos);

        // mcp-call rejects unknown JSON fields (DisallowUnknownFields)
        const RunRes mcp_unk = run_with(
            {"mcp-call", "--store=" + store_dir, "--as=emma", "--key=" + new_key_path},
            "{\"action\":\"seat_list\",\"bogus_unknown\":123}");
        CHECK(mcp_unk.rc == sec::kExitRefused);

        // mcp-call treats null optional fields as unset
        const RunRes mcp_null = run_with(
            {"mcp-call", "--store=" + store_dir, "--as=emma", "--key=" + new_key_path},
            "{\"action\":\"exec\",\"only\":[\"GH_TOKEN\"],\"command\":[\"/bin/echo\",\"ok\"],"
            "\"cwd\":null,\"timeoutSeconds\":null}",
            {},
            [](const sec::ExecInvocation&) {
                sec::ExecOutcome o;
                o.exit_code = 0;
                o.captured_stdout = "ok";
                return o;
            });
        CHECK(mcp_null.rc == sec::kExitOk);
        CHECK(mcp_null.out.find("\"ok\":true") != std::string::npos);

        // mcp-call caps stdin at 65536 bytes (fail closed on 65537+ bytes)
        const std::string huge = "{\"action\":\"seat_list\",\"cwd\":\"" + std::string(65536, 'a') + "\"}";
        const RunRes mcp_huge = run_with(
            {"mcp-call", "--store=" + store_dir, "--as=emma", "--key=" + new_key_path},
            huge);
        CHECK(mcp_huge.rc == sec::kExitRefused);
        CHECK(mcp_huge.err.find("65536") != std::string::npos);
    }

    fs::remove_all(root, ec);
    std::printf("nexus_secrets_cli_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
