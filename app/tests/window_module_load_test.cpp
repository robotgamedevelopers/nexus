// The window role's loader takes the window module this build made, and refuses any other (roadmap row 4.3): the module's
// SHA-256 compiled into the application module (window_module_sha256.h) is the only one it loads; and what it loads is
// the bytes it hashed, a private copy (a sealed memfd on Linux; elsewhere a 0600 file in a 0700 directory of its own),
// never the path again, so a module changed on disk after it was hashed is not what runs.
// Unit test: no clock, no socket; it works in its own directory (copies of the module). The change after hashing is
// made at the loader's own hook point, so it is a fixed order of steps, not a race.
#include "app/engine/window_module.h"
#include "core/crypto/pq_sign.h"
#include "window_module_sha256.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#ifndef NEXUS_WINDOW_MODULE_PATH
#error "NEXUS_WINDOW_MODULE_PATH names the window module this build made"
#endif

namespace {

int failures = 0;

void check(bool passed, const std::string& message) {
    if (passed) return;
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
}

}  // namespace

int main() {
    namespace fs = std::filesystem;
    using nexus::app::engine::load_window_module;
    const fs::path built = NEXUS_WINDOW_MODULE_PATH;
    check(built.filename() == NEXUS_WINDOW_MODULE_FILE, "the header names the module this build made");

    std::string error;
    const auto painter = load_window_module(built.string(), NEXUS_WINDOW_MODULE_SHA256, error);
    check(painter != nullptr, "the module this build made loads and makes a painter: " + error);

    // The same module with one byte more: its hash is not the build's, and it is refused before it is loaded.
    const fs::path changed = fs::current_path() / ("changed-" + built.filename().string());
    fs::copy_file(built, changed, fs::copy_options::overwrite_existing);
    {
        std::ofstream out(changed, std::ios::binary | std::ios::app);
        out.put('\0');
    }
    error.clear();
    check(load_window_module(changed.string(), NEXUS_WINDOW_MODULE_SHA256, error) == nullptr &&
              error.find("is not the one this build made") != std::string::npos,
          "a module that is not the build's is refused: " + error);

    error.clear();
    check(load_window_module((fs::current_path() / "absent").string(), NEXUS_WINDOW_MODULE_SHA256, error) == nullptr &&
              error.find("no window module") != std::string::npos,
          "a missing module is refused: " + error);

    // A symbolic link to the module this build made is not followed.
    const fs::path link = fs::current_path() / ("link-" + built.filename().string());
    std::error_code ec;
    fs::remove(link, ec);
    fs::create_symlink(built, link, ec);
    check(!ec, "make a symbolic link to the module");
    error.clear();
    check(load_window_module(link.string(), NEXUS_WINDOW_MODULE_SHA256, error) == nullptr &&
              error.find("is a symbolic link") != std::string::npos,
          "a symbolic link to the module is refused: " + error);

    // The module is changed on disk after it was hashed (overwritten in place, the same file, with bytes that are no
    // module at all): what loads is the copy of the bytes hashed, so it still loads and makes a painter.
    const fs::path swapped = fs::current_path() / ("swapped-" + built.filename().string());
    fs::copy_file(built, swapped, fs::copy_options::overwrite_existing);
    std::string original;
    {
        std::ifstream in(built, std::ios::binary);
        original.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    bool changed_after_hash = false, saw_copy = false;
    std::string copy_path;
    nexus::app::engine::WindowModuleLoadHooks hooks;
    hooks.after_hash = [&] {
        std::ofstream out(swapped, std::ios::binary | std::ios::trunc);
        out << "not a module";
        out.close();
        changed_after_hash = out.good();
    };
    hooks.before_load = [&](int fd, const std::string& path) {
        saw_copy = true;
        copy_path = path;
        // The copy holds exactly the bytes hashed.
        std::vector<std::uint8_t> got(original.size() + 1);
        const ssize_t n = ::pread(fd, got.data(), got.size(), 0);
        check(n == static_cast<ssize_t>(original.size()) &&
                  nexus::core::crypto::sha256_hex(got.data(), static_cast<std::size_t>(n)) == NEXUS_WINDOW_MODULE_SHA256,
              "the private copy holds the bytes hashed");
        check(path != swapped.string(), "the copy is not the module's own path");
#if defined(__linux__)
        // A sealed memfd: no write, no grow, no shrink, and the seals cannot be taken off.
        const int seals = ::fcntl(fd, F_GET_SEALS);
        check(seals >= 0 && (seals & F_SEAL_WRITE) && (seals & F_SEAL_GROW) && (seals & F_SEAL_SHRINK) && (seals & F_SEAL_SEAL),
              "the copy is sealed against write, grow, shrink and unsealing (seals " + std::to_string(seals) + ")");
        const char byte = 0;
        check(::pwrite(fd, &byte, 1, 0) < 0, "the sealed copy cannot be written");
        check(path.rfind("/proc/self/fd/", 0) == 0, "the copy is loaded by its descriptor");
#else
        struct stat file_st {}, dir_st {};
        check(::fstat(fd, &file_st) == 0 && (file_st.st_mode & 0777) == 0600, "the copy is its owner's alone (0600)");
        check(::stat(fs::path(path).parent_path().c_str(), &dir_st) == 0 && (dir_st.st_mode & 0777) == 0700,
              "the copy's directory is its owner's alone (0700)");
#endif
    };
    error.clear();
    const auto from_copy = load_window_module(swapped.string(), NEXUS_WINDOW_MODULE_SHA256, error, &hooks);
    check(changed_after_hash && saw_copy, "the module was changed after it was hashed, and the copy was seen");
    check(fs::file_size(swapped, ec) == std::string("not a module").size(), "the file on disk is no module by then");
    check(from_copy != nullptr, "the bytes hashed load, not the file as changed: " + error);
    check(!copy_path.empty(), "the loader named the copy it loads");
#if !defined(__linux__)
    check(!fs::exists(fs::path(copy_path).parent_path()), "the private copy and its directory are removed");
#endif
    // Its reversed witness: the same file, now changed, loaded afresh is refused.
    error.clear();
    check(load_window_module(swapped.string(), NEXUS_WINDOW_MODULE_SHA256, error) == nullptr &&
              error.find("is not the one this build made") != std::string::npos,
          "the changed file itself is refused: " + error);

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "window_module_load_test: all checks passed\n";
    return 0;
}
