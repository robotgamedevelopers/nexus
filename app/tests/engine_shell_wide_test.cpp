// ProtectedPaths with 160,000 files in a protected folder (functional, Linux: macOS takes no such reading, and makes no such
// names; apart from the others, since it takes long on a busy machine).
#include "app/engine/protected_paths.h"
#include "core/tests/check.h"
#include "shell_files_fixture.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

namespace engine = nexus::app::engine;
using namespace shell_files;

void test_a_wide_one() {
#if defined(__linux__)
    const fs::path base = fresh("wide-one");
    // Many entries cost no more than files of that size: what does not fit is told by its folder, and stays.
    const fs::path wide = base / "wide";
    const std::string name(200, 'n');
    for (int d = 0; d < 4; ++d) {
        for (int i = 0; i < 40000; ++i) put(wide / ".claude" / std::to_string(d) / (name + std::to_string(i)), "");
    }
    put(wide / ".claude" / "settings.json", "{}");
    const engine::ProtectedPaths of_wide(wide.string());
    CHECK(of_wide.restore_changed().empty());
    put(wide / ".claude" / "settings.json", "{\"x\":1}");
    CHECK(of_wide.restore_changed() == ".claude" && fs::file_size(wide / ".claude" / "settings.json") == 2u);
    CHECK(fs::exists(wide / ".claude" / "3" / (name + "39999")));
#else
    CHECK(true);
#endif
}

}  // namespace
#endif

int main() {
#if !defined(_WIN32)
    test_a_wide_one();
#else
    CHECK(true);
#endif
    return check::finish("engine_shell_wide_test");
}
