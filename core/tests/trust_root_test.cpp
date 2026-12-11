// whole.md H8: app-signing trust root must NEVER be trust-on-first-use from a CLI argument.
// Zero real time, zero sockets, zero network: calls supervisor::recovery_verb directly in-process.
#include "crypto/pq_sign.h"
#include "platform/platform.h"
#include "supervisor/supervisor.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {

int run_verb(const std::vector<std::string>& args) {
    std::FILE* sink = std::tmpfile();
    if (!sink) return 99;
    const int rc = nexus::core::supervisor::recovery_verb(args, sink, sink);
    std::fclose(sink);
    return rc;
}

}  // namespace

int main() {
    namespace fs = std::filesystem;
    namespace plat = nexus::core::platform;
    namespace crypto = nexus::core::crypto;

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

    // 1. Fresh root without trusted_keys: place-app with --sign-seeds MUST FAIL CLOSED (no TOFU!).
    const std::string root1 = (base / "root1").string();
    const int rc_tofu = run_verb({"place-app", "--root", root1, "--app", fake_app, "--sign-seeds", seeds_a});
    if (rc_tofu == 0) {
        std::fprintf(stderr, "H8 FAIL: place-app succeeded without pinned trusted_keys (TOFU still present!)\n");
        return 2;
    }
    if (fs::exists(root1 + "/trusted_keys")) {
        std::fprintf(stderr, "H8 FAIL: place-app silently created trusted_keys on first use!\n");
        return 3;
    }

    // 2. trust-key refuses malformed key files.
    const std::string bad_keys = (base / "bad_keys.pub").string();
    const std::string bad_text = "not-a-valid-key-line\n";
    if (!plat::durable_replace(bad_keys, bad_text.data(), bad_text.size()).ok()) return 4;
    if (run_verb({"trust-key", "--root", root1, "--key-file", bad_keys}) == 0) {
        std::fprintf(stderr, "H8 FAIL: trust-key accepted malformed key file\n");
        return 5;
    }
    if (fs::exists(root1 + "/trusted_keys")) {
        std::fprintf(stderr, "H8 FAIL: malformed trust-key left trusted_keys on disk\n");
        return 6;
    }

    // 3. Explicit trust-key with valid public key file pins root1/trusted_keys.
    std::string tk_a;
    if (!crypto::format_trusted_key_from_seeds(seeds_a, tk_a).ok()) return 7;
    const std::string good_keys = (base / "key_a.pub").string();
    if (!plat::durable_replace(good_keys, tk_a.data(), tk_a.size()).ok()) return 8;
    if (run_verb({"trust-key", "--root", root1, "--key-file", good_keys}) != 0) {
        std::fprintf(stderr, "H8 FAIL: trust-key failed on valid key file\n");
        return 9;
    }

    // 4. place-app with pinned key-a succeeds; place-app with unpinned key-b FAILS CLOSED.
    if (run_verb({"place-app", "--root", root1, "--app", fake_app, "--sign-seeds", seeds_a}) != 0) {
        std::fprintf(stderr, "H8 FAIL: place-app failed for explicitly pinned key-a\n");
        return 10;
    }
    if (run_verb({"place-app", "--root", root1, "--app", fake_app, "--sign-seeds", seeds_b}) == 0) {
        std::fprintf(stderr, "H8 FAIL: place-app accepted unpinned key-b\n");
        return 11;
    }

    fs::remove_all(base, ec);
    std::printf("[PASS] core_trust_root_test\n");
    return 0;
}
