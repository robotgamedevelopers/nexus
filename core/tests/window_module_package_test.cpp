// The window role's own module (application_window, roadmap row 4.3) travels in core's signed package: `core sign-app`,
// `core place-app` and `core install` take it with --window-module, its bytes are the package's window payload (in the
// build id and the signature), and core places it beside the application library in apps/<build id>/, listed in
// manifest.bin by its SHA-256. A placed build whose module was changed, removed or unlisted no longer verifies; a package
// without one places and verifies as before (where no Prax is built).
// Unit test: no clock, no socket, no process; it calls core's verbs in-process and works in its own directory.
#include "crypto/pq_sign.h"
#include "platform/platform.h"
#include "supervisor/supervisor.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#if defined(_WIN32)
#include <stdlib.h>
#else
#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#else
extern char** environ;
#endif
#endif

namespace {

namespace fs = std::filesystem;
namespace plat = nexus::core::platform;
namespace crypto = nexus::core::crypto;
namespace sup = nexus::core::supervisor;

int failures = 0, checks = 0;

void check(bool passed, const std::string& what) {
    ++checks;
    if (passed) return;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    ++failures;
}

// core's verbs refuse to run from inside a nexus session; the test's own environment is not one.
void clear_origin_env() {
#if defined(_WIN32)
    static const char* kVars[] = {"NEXUS_SESSION", "NEXUS_CONNECTION", "NEXUS_CORE_HELD", "NEXUS_GIT_GRANT",
                                  "NEXUS_AGENT", "NEXUS_PARENT", "NEXUS_CHILD"};
    for (const char* v : kVars) (void)_putenv_s(v, "");
#else
#if defined(__APPLE__)
    char** envp = *_NSGetEnviron();
#else
    char** envp = environ;
#endif
    std::vector<std::string> names;
    for (char** p = envp; p != nullptr && *p != nullptr; ++p) {
        if (std::strncmp(*p, "NEXUS_", 6) != 0) continue;
        if (const char* eq = std::strchr(*p, '=')) names.emplace_back(*p, static_cast<std::size_t>(eq - *p));
    }
    for (const auto& n : names) (void)::unsetenv(n.c_str());
#endif
}

std::string g_dir;

int verb(const std::vector<std::string>& args, std::string* out_s = nullptr, std::string* err_s = nullptr) {
    auto slurp = [](std::FILE* f) {
        std::fflush(f);
        std::rewind(f);
        std::string s;
        char buf[512];
        for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) s.append(buf, n);
        return s;
    };
    std::FILE* fo = std::fopen((g_dir + "/_out.txt").c_str(), "wb+");
    std::FILE* fe = std::fopen((g_dir + "/_err.txt").c_str(), "wb+");
    if (fo == nullptr || fe == nullptr) {
        if (fo) std::fclose(fo);
        if (fe) std::fclose(fe);
        return 99;
    }
    const int rc = sup::recovery_verb(args, fo, fe);
    if (out_s) *out_s = slurp(fo);
    if (err_s) *err_s = slurp(fe);
    std::fclose(fo);
    std::fclose(fe);
    return rc;
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

void write(const std::string& path, const std::string& bytes) {
    check(plat::durable_replace(path, bytes.data(), bytes.size()).ok(), "write " + path);
}

std::string read(const std::string& path) {
    std::string s;
    (void)plat::read_file(path, std::size_t(1) << 20, s);
    return s;
}

std::string sha_hex(const std::string& s) {
    return crypto::sha256_hex(reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
}

const char* kSeeds =
    "window-module-test:101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f:"
    "505152535455565758595a5b5c5d5e5f606162636465666768696a6b6c6d6e6f";

std::string pinned_root(const std::string& name) {
    const std::string root = g_dir + "/" + name;
    std::string line;
    check(crypto::format_trusted_key_from_seeds(kSeeds, line).ok(), "trusted key line from seeds");
    check(plat::durable_make_directory(root).ok(), "make " + root);
    write(root + "/trusted_keys", line);
    return root;
}

bool verifies(const std::string& root, const std::string& id) {
    return sup::FileRecordStore(root).verify_placed_package(id, sup::default_verifier()).ok();
}

}  // namespace

int main() {
    clear_origin_env();
    const fs::path base = fs::current_path() / "work";
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base, ec);
    g_dir = base.string();

    const std::string app = g_dir + "/application.bin", module = g_dir + "/application_window.bin";
    const std::string app_bytes = "unified-application-library", module_bytes = "the-window-role-module";
    write(app, app_bytes);
    write(module, module_bytes);
    std::string out, err;

    // 1. A package with its window module: placed beside the library, listed by its SHA-256, and verified.
    const std::string root = pinned_root("root");
    check(verb({"place-app", "--root", root, "--app", app, "--window-module", module, "--sign-seeds", kSeeds}, &out, &err) == 0,
          "place-app --window-module places: " + err);
    const std::string id = trim(out);
    const std::string dir = root + "/apps/" + id;
    check(read(dir + "/" + sup::application_library_name()) == app_bytes, "the library is in apps/<id>/");
    check(read(dir + "/" + sup::window_module_name()) == module_bytes, "the window module is beside it, byte for byte");
    check(read(dir + "/manifest.bin").find(std::string("\nwindow ") + sup::window_module_name() + " " + sha_hex(module_bytes) + "\n") !=
              std::string::npos,
          "manifest.bin lists the window module by its SHA-256");
    sup::FileRecordStore store(root);
    check(store.is_placed(id), "the build is placed");
    check(verifies(root, id), "the placed build verifies");
    sup::AppPackage loaded;
    check(store.load_placed_package(id, loaded).ok() && loaded.server_bytes == app_bytes && loaded.window_bytes == module_bytes,
          "the placed package's window payload is the module");

    // 2. The module changed after placing: the build no longer verifies; put back, it does.
    write(dir + "/" + sup::window_module_name(), "the-window-role-modulX");
    check(!verifies(root, id), "a changed window module is refused");
    write(dir + "/" + sup::window_module_name(), module_bytes);
    check(verifies(root, id), "the module put back verifies again");

    // 3. The module removed: the build is not placed and does not verify.
    fs::remove(dir + "/" + sup::window_module_name(), ec);
    check(!store.is_placed(id) && !verifies(root, id), "a placed build without its listed module is refused");
    write(dir + "/" + sup::window_module_name(), module_bytes);

    // 4. The module's line taken out of manifest.bin: the package read is then the library alone, not the build id.
    const std::string manifest = read(dir + "/manifest.bin");
    std::string unlisted = manifest;
    const std::size_t at = unlisted.find("\nwindow ");
    unlisted.erase(at + 1, unlisted.find('\n', at + 1) - at);
    write(dir + "/manifest.bin", unlisted);
    check(!verifies(root, id), "a manifest that no longer lists the module is refused");
    write(dir + "/manifest.bin", manifest);
    check(verifies(root, id), "the manifest put back verifies again");

    // 5. A package without a window module (no Prax built): no module file, no manifest line, verifies; another build id.
    const std::string plain_root = pinned_root("plain");
    check(verb({"place-app", "--root", plain_root, "--app", app, "--sign-seeds", kSeeds}, &out, &err) == 0, "place-app alone: " + err);
    const std::string plain_id = trim(out);
    check(plain_id != id, "the window module is part of the build id");
    check(!fs::exists(plain_root + "/apps/" + plain_id + "/" + sup::window_module_name()) &&
              read(plain_root + "/apps/" + plain_id + "/manifest.bin").find("\nwindow ") == std::string::npos,
          "a package without a module places none and lists none");
    sup::AppPackage plain;
    check(verifies(plain_root, plain_id) && sup::FileRecordStore(plain_root).load_placed_package(plain_id, plain).ok() &&
              plain.window_bytes == app_bytes,
          "a package without a module verifies, its window payload the library");

    // 6. The cold signing workflow: sign-app signs the module with the library; a signature made without the module does
    //    not place the package with it.
    const std::string key = g_dir + "/signer.key", pub = g_dir + "/signer.pub";
    const std::string sig_with = g_dir + "/with.sig", sig_without = g_dir + "/without.sig";
    check(verb({"keygen", "--id", "window-signer", "--out-key", key, "--out-pub", pub}, &out, &err) == 0, "keygen: " + err);
    check(verb({"sign-app", "--key", key, "--app", app, "--window-module", module, "--out", sig_with}, &out, &err) == 0,
          "sign-app --window-module: " + err);
    check(verb({"sign-app", "--key", key, "--app", app, "--out", sig_without}, &out, &err) == 0, "sign-app alone: " + err);
    const std::string cold_root = g_dir + "/cold";
    check(verb({"trust-key", "--root", cold_root, "--key-file", pub}, &out, &err) == 0, "trust-key: " + err);
    check(verb({"place-app", "--root", cold_root, "--app", app, "--window-module", module, "--signature-file", sig_without}, &out,
               &err) != 0 &&
              !fs::exists(cold_root + "/apps"),
          "a signature that does not cover the module is refused before anything is placed");
    check(verb({"place-app", "--root", cold_root, "--app", app, "--window-module", module, "--signature-file", sig_with}, &out, &err) ==
                  0 &&
              trim(out) == id && verifies(cold_root, id),
          "the module signed with the library places the same build: " + err);

    // 7. Refusals: a module that is missing, empty, or the library itself.
    check(verb({"place-app", "--root", plain_root, "--app", app, "--window-module", g_dir + "/absent", "--sign-seeds", kSeeds}, &out,
               &err) != 0,
          "a missing window module is refused");
    write(g_dir + "/empty.bin", "");
    check(verb({"place-app", "--root", plain_root, "--app", app, "--window-module", g_dir + "/empty.bin", "--sign-seeds", kSeeds},
               &out, &err) != 0,
          "an empty window module is refused");
    check(verb({"place-app", "--root", plain_root, "--app", app, "--window-module", app, "--sign-seeds", kSeeds}, &out, &err) != 0,
          "the library given as its own window module is refused");

    fs::remove_all(base, ec);
    if (checks == 0) {
        std::fprintf(stderr, "no check ran\n");
        return 1;
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d of %d checks failed\n", failures, checks);
        return 1;
    }
    std::printf("window_module_package_test: %d checks passed\n", checks);
    return 0;
}
