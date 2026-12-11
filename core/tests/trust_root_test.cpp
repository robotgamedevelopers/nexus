// whole.md H8: app-signing trust root must NEVER be trust-on-first-use from a CLI argument,
// existing trust roots must not be overwritten without --replace, and keygen/sign-app/trust-key
// provide a cold-followable explicit signing workflow.
// Zero real time, zero sockets, zero network: calls supervisor::recovery_verb directly in-process.
#include "crypto/pq_sign.h"
#include "platform/platform.h"
#include "supervisor/supervisor.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>
#include <cstring>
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

int run_verb(const std::vector<std::string>& args, std::string* out_s = nullptr, std::string* err_s = nullptr) {
    std::FILE* fo = std::tmpfile();
    std::FILE* fe = std::tmpfile();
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

    // 1. Fresh root without trusted_keys: place-app with --sign-seeds MUST FAIL CLOSED with "trusted_keys missing".
    const std::string root1 = (base / "nested" / "root1").string();
    std::string out_s, err_s;
    const int rc_tofu = run_verb({"place-app", "--root", root1, "--app", fake_app, "--sign-seeds", seeds_a}, &out_s, &err_s);
    if (rc_tofu == 0 || err_s.find("trusted_keys missing") == std::string::npos) {
        std::fprintf(stderr, "H8 FAIL: expected trusted_keys missing refusal, got rc=%d err=%s\n", rc_tofu, err_s.c_str());
        return 2;
    }
    if (fs::exists(root1 + "/trusted_keys")) {
        std::fprintf(stderr, "H8 FAIL: place-app silently created trusted_keys on first use!\n");
        return 3;
    }

    // 2. trust-key refuses malformed key files and leaves no trusted_keys.
    const std::string bad_keys = (base / "bad_keys.pub").string();
    const std::string bad_text = "not-a-valid-key-line\n";
    if (!plat::durable_replace(bad_keys, bad_text.data(), bad_text.size()).ok()) return 4;
    if (run_verb({"trust-key", "--root", root1, "--key-file", bad_keys}, &out_s, &err_s) == 0) {
        std::fprintf(stderr, "H8 FAIL: trust-key accepted malformed key file\n");
        return 5;
    }
    if (fs::exists(root1 + "/trusted_keys")) return 6;

    // 3. Explicit trust-key creates missing nested root and pins key-a.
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

    // 4. place-app with pinned key-a succeeds; unpinned key-b FAILS CLOSED.
    if (run_verb({"place-app", "--root", root1, "--app", fake_app, "--sign-seeds", seeds_a}, &out_s, &err_s) != 0) {
        std::fprintf(stderr, "H8 FAIL: place-app failed for pinned key-a: %s\n", err_s.c_str());
        return 12;
    }
    if (run_verb({"place-app", "--root", root1, "--app", fake_app, "--sign-seeds", seeds_b}, &out_s, &err_s) == 0) {
        std::fprintf(stderr, "H8 FAIL: place-app accepted unpinned key-b\n");
        return 13;
    }

    // 5. Overwriting existing different trusted_keys WITHOUT --replace MUST FAIL CLOSED!
    if (run_verb({"trust-key", "--root", root1, "--key-file", keys_b_file}, &out_s, &err_s) == 0 ||
        err_s.find("--replace") == std::string::npos) {
        std::fprintf(stderr, "H8 FAIL: trust-key overwrote existing pin without --replace (err=%s)\n", err_s.c_str());
        return 14;
    }
    // With --replace: succeeds, prints old & new sha256 fingerprints, and switches pin to key-b.
    if (run_verb({"trust-key", "--root", root1, "--key-file", keys_b_file, "--replace"}, &out_s, &err_s) != 0 ||
        out_s.find("old_sha256=") == std::string::npos || out_s.find("new_sha256=") == std::string::npos || out_s.find("last-good recovery will fail") == std::string::npos) {
        std::fprintf(stderr, "H8 FAIL: trust-key --replace failed or missed fingerprints (out=%s err=%s)\n", out_s.c_str(), err_s.c_str());
        return 15;
    }
    if (run_verb({"place-app", "--root", root1, "--app", fake_app, "--sign-seeds", seeds_b}, &out_s, &err_s) != 0) {
        std::fprintf(stderr, "H8 FAIL: place-app failed for newly replaced key-b: %s\n", err_s.c_str());
        return 16;
    }

    // 6. Full cold workflow: keygen -> sign-app -> trust-key -> place-app --signature-file.
    const std::string root2 = (base / "cold_root").string();
    const std::string priv_key = (base / "cold.key").string();
    const std::string pub_key = (base / "cold.pub").string();
    const std::string sig_file = (base / "app.sig").string();
    if (run_verb({"keygen", "--id", "cold-mac", "--out-key", priv_key, "--out-pub", pub_key}, &out_s, &err_s) != 0) {
        std::fprintf(stderr, "H8 FAIL: keygen failed: %s\n", err_s.c_str());
        return 17;
    }
    if (run_verb({"sign-app", "--key", priv_key, "--app", fake_app, "--out", sig_file}, &out_s, &err_s) != 0) {
        std::fprintf(stderr, "H8 FAIL: sign-app failed: %s\n", err_s.c_str());
        return 18;
    }
    if (run_verb({"trust-key", "--root", root2, "--key-file", pub_key}, &out_s, &err_s) != 0) {
        std::fprintf(stderr, "H8 FAIL: trust-key cold failed: %s\n", err_s.c_str());
        return 19;
    }
    if (run_verb({"place-app", "--root", root2, "--app", fake_app, "--signature-file", sig_file}, &out_s, &err_s) != 0) {
        std::fprintf(stderr, "H8 FAIL: place-app --signature-file failed: %s\n", err_s.c_str());
        return 20;
    }

    // 7. Verify --replace warning and trusted_keys.log append on root1.
    std::string log_text;
    if (!plat::read_file(root1 + "/trusted_keys.log", 65536, log_text).ok() ||
        log_text.find("replace old_sha256=") == std::string::npos) {
        std::fprintf(stderr, "H8 FAIL: trusted_keys.log missing replace entry\n");
        return 21;
    }

    // 8. keygen refuses overwrite without --force, rejects bad --id, and allows overwrite with --force.
    if (run_verb({"keygen", "--id", "cold-mac", "--out-key", priv_key, "--out-pub", pub_key}, &out_s, &err_s) == 0 ||
        err_s.find("--force") == std::string::npos) {
        std::fprintf(stderr, "H8 FAIL: keygen overwrote existing key without --force (err=%s)\n", err_s.c_str());
        return 22;
    }
    if (run_verb({"keygen", "--id", "bad id", "--out-key", (base / "bad.key").string(), "--out-pub", (base / "bad.pub").string()}, &out_s, &err_s) == 0) {
        std::fprintf(stderr, "H8 FAIL: keygen accepted whitespace in --id\n");
        return 23;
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

    // 10. Symlinked trusted_keys is refused with explicit symlink message (not "missing").
    const std::string sym_root = (base / "sym_root").string();
    fs::create_directories(sym_root, ec);
    fs::create_symlink(keys_a_file, fs::path(sym_root) / "trusted_keys", ec);
    if (run_verb({"place-app", "--root", sym_root, "--app", fake_app, "--sign-seeds", seeds_a}, &out_s, &err_s) == 0 ||
        err_s.find("symlink") == std::string::npos) {
        std::fprintf(stderr, "H8 FAIL: symlinked trusted_keys not refused as symlink (err=%s)\n", err_s.c_str());
        return 27;
    }

    // 11. --replace fails closed if trusted_keys.log cannot be appended (e.g. directory in its place).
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
#endif

    fs::remove_all(base, ec);
    std::printf("[PASS] core_trust_root_test\n");
    return 0;
}
