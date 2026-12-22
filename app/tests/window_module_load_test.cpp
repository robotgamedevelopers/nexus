// The window role's loader takes the window module this build made, and refuses any other (roadmap row 4.3): the module's
// SHA-256 compiled into the application module (window_module_sha256.h) is the only one it loads.
// Unit test: no clock, no socket; it works in its own directory (a changed copy of the module).
#include "app/engine/window_module.h"
#include "window_module_sha256.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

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

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "window_module_load_test: all checks passed\n";
    return 0;
}
