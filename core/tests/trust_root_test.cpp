// whole.md H8: app-signing trust root must NEVER be trust-on-first-use from a CLI argument,
// existing trust roots must not be overwritten without --replace (including unreadable 000 files),
// refused install / place-app / trust-key calls must perform zero filesystem mutations,
// re-placing an already-placed build after trust-key --replace must rewrite its manifest signature,
// and keygen/sign-app/trust-key provide a cold-followable explicit signing workflow.
// Zero real time, zero sockets, zero network: calls supervisor::recovery_verb directly in-process.
#include "crypto/pq_sign.h"
#include "platform/platform.h"
#include "supervisor/supervisor.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#if defined(_WIN32)
#include <process.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#else
extern char** environ;
#endif
#endif

namespace {

void clear_origin_env() {
#if defined(_WIN32)
    static const char* kVars[] = {
        "NEXUS_SESSION", "NEXUS_CONNECTION", "NEXUS_CORE_HELD", "NEXUS_GIT_GRANT",
        "NEXUS_AGENT", "NEXUS_PARENT", "NEXUS_CHILD",
    };
    for (const char* v : kVars) (void)_putenv_s(v, "");
#else
#if defined(__APPLE__)
    char** envp = *_NSGetEnviron();
#else
    char** envp = environ;
#endif
    std::vector<std::string> to_unset;
    if (envp) {
        for (char** p = envp; *p != nullptr; ++p) {
            const char* entry = *p;
            if (std::strncmp(entry, "NEXUS_", 6) == 0) {
                const char* eq = std::strchr(entry, '=');
                if (eq && eq > entry) to_unset.emplace_back(entry, static_cast<std::size_t>(eq - entry));
            }
        }
    }
    for (const auto& name : to_unset) (void)::unsetenv(name.c_str());
#endif
}

std::string read_tmp(std::FILE* f) {
    std::fflush(f);
    std::rewind(f);
    std::string out;
    char buf[512];
    for (;;) {
        const std::size_t n = std::fread(buf, 1, sizeof(buf), f);
        if (n == 0) break;
        out.append(buf, n);
    }
    return out;
}

std::string trim_ws(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && (s[i] == '\n' || s[i] == '\r' || s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

std::string extract_tag_hex(const std::string& text, const std::string& prefix) {
    const std::size_t p = text.find(prefix);
    if (p == std::string::npos) return {};
    const std::size_t start = p + prefix.size();
    std::size_t end = start;
    while (end < text.size() && std::isxdigit(static_cast<unsigned char>(text[end]))) ++end;
    return text.substr(start, end - start);
}

std::string g_cap_dir;

int run_verb(const std::vector<std::string>& args, std::string* out_s = nullptr, std::string* err_s = nullptr) {
    const std::string po = g_cap_dir + "/_cap_out.txt";
    const std::string pe = g_cap_dir + "/_cap_err.txt";
    std::FILE* fo = std::fopen(po.c_str(), "wb+");
    std::FILE* fe = std::fopen(pe.c_str(), "wb+");
    if (!fo || !fe) {
        if (fo) std::fclose(fo);
        if (fe) std::fclose(fe);
        return 99;
    }
    const int rc = nexus::core::supervisor::recovery_verb(args, fo, fe);
    if (out_s) *out_s = read_tmp(fo);
    if (err_s) *err_s = read_tmp(fe);
    std::fclose(fo);
    std::fclose(fe);
    return rc;
}

}  // namespace

int main() {
    namespace fs = std::filesystem;
    namespace plat = nexus::core::platform;
    namespace crypto = nexus::core::crypto;
    namespace sup = nexus::core::supervisor;

    clear_origin_env();

#if defined(_WIN32)
    const auto pid = static_cast<unsigned long>(_getpid());
#else
    const auto pid = static_cast<unsigned long>(::getpid());
#endif
    const fs::path base = fs::temp_directory_path() / ("nexus_h8_trust_root_test_" + std::to_string(pid));
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base, ec);
    g_cap_dir = base.string();

    const std::string fake_app = (base / "app.bin").string();
    const std::string fake_bytes = "nexus-v2-h8-fake-app-payload";
    if (!plat::durable_replace(fake_app, fake_bytes.data(), fake_bytes.size()).ok()) {
        std::fprintf(stderr, "failed to write fake app\n");
        return 1;
    }

    const std::string seeds_a =
        "key-a:"
        "101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f:"
        "505152535455565758595a5b5c5d5e5f606162636465666768696a6b6c6d6e6f";
    const std::string seeds_b =
        "key-b:"
        "202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f:"
        "606162636465666768696a6b6c6d6e6f707172737475767778797a7b7c7d7e7f";

    // 1. Fresh root without trusted_keys: place-app with --sign-seeds MUST FAIL CLOSED with zero filesystem mutation.
    const std::string root1 = (base / "nested" / "root1").string();
    std::string out_s, err_s;
    const int rc_tofu = run_verb({"place-app", "--root", root1, "--app", fake_app, "--sign-seeds", seeds_a}, &out_s, &err_s);
    if (rc_tofu == 0 || err_s.find("trusted_keys missing") == std::string::npos) {
        std::fprintf(stderr, "H8 FAIL: expected trusted_keys missing refusal, got rc=%d err=%s\n", rc_tofu, err_s.c_str());
        return 2;
    }
    if (fs::exists(root1) || fs::exists(root1 + "/trusted_keys") || fs::exists(root1 + "/supervisor.lock")) {
        std::fprintf(stderr, "H8 FAIL: refused place-app mutated filesystem at %s\n", root1.c_str());
        return 3;
    }

    // 2. trust-key refuses malformed key files and leaves zero directories or files at root1.
    const std::string bad_keys = (base / "bad_keys.pub").string();
    const std::string bad_text = "not-a-valid-key-line\n";
    if (!plat::durable_replace(bad_keys, bad_text.data(), bad_text.size()).ok()) return 4;
    if (run_verb({"trust-key", "--root", root1, "--key-file", bad_keys}, &out_s, &err_s) == 0) {
        std::fprintf(stderr, "H8 FAIL: trust-key accepted malformed key file\n");
        return 5;
    }
    if (fs::exists(root1) || fs::exists(root1 + "/trusted_keys")) {
        std::fprintf(stderr, "H8 FAIL: refused trust-key created root directory or trusted_keys\n");
        return 6;
    }

    // 3. Explicit trust-key creates missing nested root and pins key-a; refused place-app on clean pinned root
    //    (unsigned, wrong key, bad signature) creates ZERO supervisor.lock, record.slot.a, or apps/!
    std::string tk_a, tk_b;
    if (!crypto::format_trusted_key_from_seeds(seeds_a, tk_a).ok()) return 7;
    if (!crypto::format_trusted_key_from_seeds(seeds_b, tk_b).ok()) return 8;
    const std::string keys_a_file = (base / "key_a.pub").string();
    const std::string keys_b_file = (base / "key_b.pub").string();
    if (!plat::durable_replace(keys_a_file, tk_a.data(), tk_a.size()).ok()) return 9;
    if (!plat::durable_replace(keys_b_file, tk_b.data(), tk_b.size()).ok()) return 10;
    if (run_verb({"trust-key", "--root", root1, "--key-file", keys_a_file}, &out_s, &err_s) != 0) {
        std::fprintf(stderr, "H8 FAIL: trust-key failed on valid key file: %s\n", err_s.c_str());
        return 11;
    }
    const std::string fp_a_from_trust = extract_tag_hex(out_s, "pub_sha256=");
    if (fp_a_from_trust.size() != 64) {
        std::fprintf(stderr, "H8 FAIL: initial trust-key did not print 64-hex pub_sha256 (out=%s)\n", out_s.c_str());
        return 11;
    }

    // Refused place-app calls (including empty app binary) BEFORE any successful place-app on root1
    // MUST NOT create supervisor.lock, record slots, ballast, or apps/!
    const std::string empty_app = (base / "empty_app.bin").string();
    if (!plat::durable_replace(empty_app, "", 0).ok()) return 12;
    if (run_verb({"place-app", "--root", root1, "--app", fake_app}, &out_s, &err_s) == 0 ||
        run_verb({"place-app", "--root", root1, "--app", fake_app, "--sign-seeds", seeds_b}, &out_s, &err_s) == 0 ||
        run_verb({"place-app", "--root", root1, "--app", fake_app, "--signature", "NXSIG1 key-a deadbeef deadbeef"}, &out_s, &err_s) == 0 ||
        run_verb({"place-app", "--root", root1, "--app", empty_app, "--sign-seeds", seeds_a}, &out_s, &err_s) == 0) {
        std::fprintf(stderr, "H8 FAIL: place-app accepted unsigned, untrusted, malformed signature, or empty app\n");
        return 12;
    }
    for (const char* forbidden : {"/supervisor.lock", "/record.slot.a", "/record.slot.b", "/ballast", "/apps"}) {
        if (fs::exists(root1 + forbidden)) {
            std::fprintf(stderr, "H8 FAIL: refused place-app created %s%s\n", root1.c_str(), forbidden);
            return 12;
        }
    }

    // Also verify refused place-app on a root with malformed trusted_keys creates zero lock/slots,
    // and refused `core install` (bad signature or missing trusted_keys) creates ZERO root directory or files!
    const std::string malformed_root = (base / "malformed_tk_root").string();
    fs::create_directories(malformed_root, ec);
    if (!plat::durable_replace(malformed_root + "/trusted_keys", bad_text.data(), bad_text.size()).ok()) return 12;
    if (run_verb({"place-app", "--root", malformed_root, "--app", fake_app, "--sign-seeds", seeds_a}, &out_s, &err_s) == 0 ||
        fs::exists(malformed_root + "/supervisor.lock") || fs::exists(malformed_root + "/record.slot.a")) {
        std::fprintf(stderr, "H8 FAIL: malformed trusted_keys place-app created lock or record slots\n");
        return 12;
    }

    const std::string install_bad_root = (base / "install_bad_root").string();
    if (run_verb({"install", "--root", install_bad_root, "--executable", fake_app, "--install-boot",
                  "--trusted-keys", keys_a_file, "--app", fake_app, "--sign-seeds", seeds_b},
                 &out_s, &err_s) == 0 ||
        fs::exists(install_bad_root)) {
        std::fprintf(stderr, "H8 FAIL: refused `core install` with bad app signature created %s (err=%s)\n",
                     install_bad_root.c_str(), err_s.c_str());
        return 12;
    }
    if (run_verb({"install", "--root", install_bad_root, "--executable", fake_app, "--install-boot",
                  "--app", fake_app, "--sign-seeds", seeds_a},
                 &out_s, &err_s) == 0 ||
        fs::exists(install_bad_root)) {
        std::fprintf(stderr, "H8 FAIL: refused `core install` without trusted-keys created %s\n", install_bad_root.c_str());
        return 12;
    }

    // 4. place-app with pinned key-a succeeds and verifies on disk.
    if (run_verb({"place-app", "--root", root1, "--app", fake_app, "--sign-seeds", seeds_a}, &out_s, &err_s) != 0) {
        std::fprintf(stderr, "H8 FAIL: place-app failed for pinned key-a: %s\n", err_s.c_str());
        return 13;
    }
    const std::string placed_id = trim_ws(out_s);
    if (placed_id.empty() || !sup::FileRecordStore(root1).verify_placed_package(placed_id, sup::default_verifier()).ok()) {
        std::fprintf(stderr, "H8 FAIL: placed build '%s' failed verify_placed_package under key-a\n", placed_id.c_str());
        return 13;
    }

    // 5. Overwriting existing different trusted_keys WITHOUT --replace MUST FAIL CLOSED!
    if (run_verb({"trust-key", "--root", root1, "--key-file", keys_b_file}, &out_s, &err_s) == 0 ||
        err_s.find("--replace") == std::string::npos) {
        std::fprintf(stderr, "H8 FAIL: trust-key overwrote existing pin without --replace (err=%s)\n", err_s.c_str());
        return 14;
    }
    // With --replace: succeeds, prints old & new canonical key-bytes sha256 fingerprints, and switches pin to key-b.
    if (run_verb({"trust-key", "--root", root1, "--key-file", keys_b_file, "--replace"}, &out_s, &err_s) != 0 ||
        out_s.find("old_sha256=" + fp_a_from_trust) == std::string::npos ||
        out_s.find("new_sha256=") == std::string::npos ||
        out_s.find("last-good recovery will fail") == std::string::npos ||
        out_s.find("core shun <ROOT> clear <ID>") == std::string::npos) {
        std::fprintf(stderr, "H8 FAIL: trust-key --replace failed or missed fingerprints (out=%s err=%s)\n", out_s.c_str(), err_s.c_str());
        return 15;
    }
    // Immediately after --replace (before re-signing), the already-placed build MUST FAIL verification and last-good recovery!
    if (sup::FileRecordStore(root1).verify_placed_package(placed_id, sup::default_verifier()).ok()) {
        std::fprintf(stderr, "H8 FAIL: placed build still verified with old key-a signature after --replace to key-b!\n");
        return 15;
    }
    if (run_verb({"last-good", root1}, &out_s, &err_s) == 0) {
        std::fprintf(stderr, "H8 FAIL: `core last-good` accepted unverified build after --replace!\n");
        return 15;
    }
    // Re-signing the SAME build bytes with key-b and running place-app MUST rewrite the placed manifest and restore verification!
    if (run_verb({"place-app", "--root", root1, "--app", fake_app, "--sign-seeds", seeds_b}, &out_s, &err_s) != 0 ||
        trim_ws(out_s) != placed_id) {
        std::fprintf(stderr, "H8 FAIL: re-placing same build with newly replaced key-b failed: out=%s err=%s\n", out_s.c_str(), err_s.c_str());
        return 16;
    }
    if (!sup::FileRecordStore(root1).verify_placed_package(placed_id, sup::default_verifier()).ok()) {
        std::fprintf(stderr, "H8 FAIL: re-placed build STILL failed verify_placed_package (manifest not rewritten)!\n");
        return 16;
    }
    if (run_verb({"last-good", root1}, &out_s, &err_s) != 0 || out_s.find("last_good=" + placed_id) == std::string::npos) {
        std::fprintf(stderr, "H8 FAIL: `core last-good` failed after re-signing placed build: out=%s err=%s\n", out_s.c_str(), err_s.c_str());
        return 16;
    }

    // 6. Full cold workflow: keygen -> sign-app -> trust-key -> place-app --signature-file,
    //    AND canonical key-bytes pub_sha256 parity across keygen, trust-key, and uppercase/commented .pub formatting!
    const std::string root2 = (base / "cold_root").string();
    const std::string priv_key = (base / "cold.key").string();
    const std::string pub_key = (base / "cold.pub").string();
    const std::string sig_file = (base / "app.sig").string();
    if (run_verb({"keygen", "--id", "cold-mac", "--out-key", priv_key, "--out-pub", pub_key}, &out_s, &err_s) != 0) {
        std::fprintf(stderr, "H8 FAIL: keygen failed: %s\n", err_s.c_str());
        return 17;
    }
    const std::string keygen_fp = extract_tag_hex(out_s, "pub_sha256=");
    if (keygen_fp.size() != 64) {
        std::fprintf(stderr, "H8 FAIL: keygen missing 64-hex pub_sha256 (out=%s)\n", out_s.c_str());
        return 17;
    }
    if (run_verb({"sign-app", "--key", priv_key, "--app", fake_app, "--out", sig_file}, &out_s, &err_s) != 0) {
        std::fprintf(stderr, "H8 FAIL: sign-app failed: %s\n", err_s.c_str());
        return 18;
    }
    if (run_verb({"trust-key", "--root", root2, "--key-file", pub_key}, &out_s, &err_s) != 0 ||
        extract_tag_hex(out_s, "pub_sha256=") != keygen_fp) {
        std::fprintf(stderr, "H8 FAIL: trust-key pub_sha256 did not match keygen pub_sha256 (keygen=%s out=%s err=%s)\n",
                     keygen_fp.c_str(), out_s.c_str(), err_s.c_str());
        return 19;
    }
    {
        std::string pub_raw;
        if (!plat::read_file(pub_key, 65536, pub_raw).ok()) return 19;
        const std::size_t sp1 = pub_raw.find(' ');
        std::string upper_pub = "# comment line ignored\n" + pub_raw.substr(0, sp1);
        for (std::size_t i = sp1; i < pub_raw.size(); ++i) {
            upper_pub.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(pub_raw[i]))));
        }
        const std::string upper_pub_file = (base / "cold_upper.pub").string();
        if (!plat::durable_replace(upper_pub_file, upper_pub.data(), upper_pub.size()).ok()) return 19;
        if (run_verb({"trust-key", "--root", (base / "upper_root").string(), "--key-file", upper_pub_file}, &out_s, &err_s) != 0 ||
            extract_tag_hex(out_s, "pub_sha256=") != keygen_fp) {
            std::fprintf(stderr, "H8 FAIL: uppercase hex changed canonical key-bytes pub_sha256 (out=%s)\n", out_s.c_str());
            return 19;
        }
    }
    if (run_verb({"place-app", "--root", root2, "--app", fake_app, "--signature-file", sig_file}, &out_s, &err_s) != 0) {
        std::fprintf(stderr, "H8 FAIL: place-app --signature-file failed: %s\n", err_s.c_str());
        return 20;
    }

    // 7. Verify --replace intent-then-committed audit entries in trusted_keys.log on root1,
    //    AND verify B1: a regular read-only trusted_keys.log (passing the regular-file pre-check and failing inside
    //    append_audit_line_durable) fails closed BEFORE touching trusted_keys!
    std::string log_text;
    if (!plat::read_file(root1 + "/trusted_keys.log", 65536, log_text).ok()) {
        std::fprintf(stderr, "H8 FAIL: could not read trusted_keys.log\n");
        return 21;
    }
    const std::size_t pos_intent = log_text.find("replace-intent old_sha256=" + fp_a_from_trust + " new_sha256=");
    const std::size_t pos_committed = log_text.find("replace-committed old_sha256=" + fp_a_from_trust + " new_sha256=");
    if (pos_intent == std::string::npos || pos_committed == std::string::npos || pos_intent >= pos_committed) {
        std::fprintf(stderr, "H8 FAIL: trusted_keys.log missing ordered replace-intent/replace-committed entries (log=%s)\n",
                     log_text.c_str());
        return 21;
    }
    bool test_readonly_log = true;
#if !defined(_WIN32)
    if (::geteuid() == 0) test_readonly_log = false;
#endif
    if (test_readonly_log) {
        const std::string ro_log_root = (base / "ro_log_root").string();
        if (run_verb({"trust-key", "--root", ro_log_root, "--key-file", keys_a_file}, &out_s, &err_s) != 0) return 21;
        const std::string ro_log_path = ro_log_root + "/trusted_keys.log";
        const std::string seed_log = "# existing regular audit log\n";
        if (!plat::durable_replace(ro_log_path, seed_log.data(), seed_log.size()).ok()) return 21;
        fs::permissions(ro_log_path, fs::perms::owner_read, fs::perm_options::replace, ec);
        if (ec) {
            std::fprintf(stderr, "H8 FAIL: could not mark trusted_keys.log read-only: %s\n", ec.message().c_str());
            return 21;
        }
        const int rc_ro = run_verb({"trust-key", "--root", ro_log_root, "--key-file", keys_b_file, "--replace"}, &out_s, &err_s);
        fs::permissions(ro_log_path, fs::perms::owner_all, fs::perm_options::replace, ec);
        if (rc_ro == 0 || err_s.find("trusted_keys.log") == std::string::npos) {
            std::fprintf(stderr, "H8 FAIL: --replace succeeded despite read-only 0400 trusted_keys.log (rc=%d err=%s)\n",
                         rc_ro, err_s.c_str());
            return 21;
        }
        std::string ro_tk_after;
        if (!plat::read_file(ro_log_root + "/trusted_keys", 4096, ro_tk_after).ok() || ro_tk_after != tk_a) {
            std::fprintf(stderr, "H8 FAIL: failed --replace on 0400 trusted_keys.log mutated trusted_keys!\n");
            return 21;
        }
    }

    // 8. keygen refuses overwrite without --force, enforces strict pq_sign key_id rules, and allows overwrite with --force.
    if (run_verb({"keygen", "--id", "cold-mac", "--out-key", priv_key, "--out-pub", pub_key}, &out_s, &err_s) == 0 ||
        err_s.find("--force") == std::string::npos) {
        std::fprintf(stderr, "H8 FAIL: keygen overwrote existing key without --force (err=%s)\n", err_s.c_str());
        return 22;
    }
    for (const char* bad_id : {"bad id", "-", "bad$id", "a2345678901234567890123456789012345678901234567890123456789012345"}) {
        if (run_verb({"keygen", "--id", bad_id, "--out-key", (base / "bad.key").string(), "--out-pub", (base / "bad.pub").string()}, &out_s, &err_s) == 0) {
            std::fprintf(stderr, "H8 FAIL: keygen accepted invalid --id '%s'\n", bad_id);
            return 23;
        }
        std::string ignored_line;
        const std::string bad_spec = std::string(bad_id) +
            ":101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f"
            ":505152535455565758595a5b5c5d5e5f606162636465666768696a6b6c6d6e6f";
        if (crypto::format_trusted_key_from_seeds(bad_spec, ignored_line).ok()) {
            std::fprintf(stderr, "H8 FAIL: format_trusted_key_from_seeds accepted invalid key_id '%s'\n", bad_id);
            return 23;
        }
    }
    if (run_verb({"keygen", "--id", "cold-mac-2", "--out-key", priv_key, "--out-pub", pub_key, "--force"}, &out_s, &err_s) != 0) {
        std::fprintf(stderr, "H8 FAIL: keygen --force failed: %s\n", err_s.c_str());
        return 24;
    }

#if !defined(_WIN32)
    // 9. sign-app refuses group/world-readable private key.
    if (::chmod(priv_key.c_str(), 0644) != 0) return 25;
    if (run_verb({"sign-app", "--key", priv_key, "--app", fake_app, "--out", sig_file}, &out_s, &err_s) == 0 ||
        err_s.find("0600") == std::string::npos) {
        std::fprintf(stderr, "H8 FAIL: sign-app accepted 0644 private key (err=%s)\n", err_s.c_str());
        return 26;
    }

    // 10. Symlinked trusted_keys is refused with explicit symlink message (not "missing") and zero lock/slot creation.
    const std::string sym_root = (base / "sym_root").string();
    fs::create_directories(sym_root, ec);
    fs::create_symlink(keys_a_file, fs::path(sym_root) / "trusted_keys", ec);
    if (run_verb({"place-app", "--root", sym_root, "--app", fake_app, "--sign-seeds", seeds_a}, &out_s, &err_s) == 0 ||
        err_s.find("symlink") == std::string::npos || fs::exists(sym_root + "/supervisor.lock")) {
        std::fprintf(stderr, "H8 FAIL: symlinked trusted_keys not refused cleanly (err=%s)\n", err_s.c_str());
        return 27;
    }
    if (run_verb({"trust-key", "--root", sym_root, "--key-file", keys_b_file, "--replace"}, &out_s, &err_s) == 0 ||
        err_s.find("symlink") == std::string::npos) {
        std::fprintf(stderr, "H8 FAIL: trust-key --replace accepted symlinked trusted_keys (err=%s)\n", err_s.c_str());
        return 27;
    }

    // 11. --replace fails closed if trusted_keys.log cannot be appended (directory in its place), leaving trusted_keys intact.
    const std::string log_fail_root = (base / "log_fail_root").string();
    if (run_verb({"trust-key", "--root", log_fail_root, "--key-file", keys_a_file}, &out_s, &err_s) != 0) return 28;
    fs::create_directories(fs::path(log_fail_root) / "trusted_keys.log", ec);
    if (run_verb({"trust-key", "--root", log_fail_root, "--key-file", keys_b_file, "--replace"}, &out_s, &err_s) == 0 ||
        err_s.find("trusted_keys.log") == std::string::npos) {
        std::fprintf(stderr, "H8 FAIL: --replace succeeded despite unwritable trusted_keys.log (err=%s)\n", err_s.c_str());
        return 29;
    }
    std::string still_a;
    if (!plat::read_file(log_fail_root + "/trusted_keys", 4096, still_a).ok() || still_a != tk_a) {
        std::fprintf(stderr, "H8 FAIL: failed --replace mutated trusted_keys\n");
        return 30;
    }

    // 12. Fix 5: chmod 000 trusted_keys MUST still be treated as present (NOT absent!), refusing trust-key without --replace!
    if (::geteuid() != 0) {
        const std::string mode000_root = (base / "mode000_root").string();
        if (run_verb({"trust-key", "--root", mode000_root, "--key-file", keys_a_file}, &out_s, &err_s) != 0) return 31;
        const std::string mode000_tk = mode000_root + "/trusted_keys";
        if (::chmod(mode000_tk.c_str(), 0000) != 0) return 32;
        const int rc_000 = run_verb({"trust-key", "--root", mode000_root, "--key-file", keys_b_file}, &out_s, &err_s);
        (void)::chmod(mode000_tk.c_str(), 0600);
        if (rc_000 == 0 || err_s.find("--replace") == std::string::npos) {
            std::fprintf(stderr, "H8 FAIL: chmod 000 trusted_keys treated as absent or overwritten without --replace (rc=%d err=%s)\n",
                         rc_000, err_s.c_str());
            return 33;
        }
        std::string mode000_after;
        if (!plat::read_file(mode000_tk, 4096, mode000_after).ok() || mode000_after != tk_a ||
            fs::exists(mode000_root + "/trusted_keys.log")) {
            std::fprintf(stderr, "H8 FAIL: chmod 000 trusted_keys was mutated\n");
            return 34;
        }
    }
#endif

    fs::remove_all(base, ec);
    std::printf("[PASS] core_trust_root_test\n");
    return 0;
}
