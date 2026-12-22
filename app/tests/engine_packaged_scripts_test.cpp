// The packaged scripts built into the server are the release's scripts tree, module for module (roadmap 3.4): the
// names StarlarkHost::load_game_tree gives them, in its order, byte for byte. A build whose floor went stale against
// scripts/ (a module added, removed or edited without the embed being rebuilt) fails here. That the floor compiles and
// passes its own self-checks inside the server is app_engine_last_good_boot_test's step 4, also on every pull request.
#include "app/engine/packaged_scripts.h"
#include "tests/check.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace packaged = nexus::app::engine::packaged_scripts;

int main() {
    const fs::path root = fs::path(NEXUS_REPO_ROOT);
    std::vector<fs::path> files;
    for (const char* area : {"prelude", "policy", "tools", "fleet", "sprint", "views"}) {
        const fs::path dir = root / "scripts" / area;
        if (!fs::exists(dir)) continue;
        for (const auto& e : fs::directory_iterator(dir)) {
            const std::string name = e.path().filename().string();
            if (e.is_regular_file() && !name.empty() && name[0] != '.' && e.path().extension() == ".star") {
                files.push_back(e.path());
            }
        }
    }
    std::sort(files.begin(), files.end());

    const auto modules = packaged::modules();
    CHECK(!modules.empty());
    CHECK(modules.size() == packaged::kModuleCount);
    CHECK(modules.size() == files.size());
    for (std::size_t i = 0; i < std::min(modules.size(), files.size()); ++i) {
        std::ifstream in(files[i], std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        const std::string name = files[i].lexically_relative(root).generic_string();
        check::report(modules[i].name == name, "module name", __FILE__, __LINE__, modules[i].name + " vs " + name);
        check::report(modules[i].source == text.str(), "module source", __FILE__, __LINE__, name);
    }
    return check::finish("app_engine_packaged_scripts_test");
}
