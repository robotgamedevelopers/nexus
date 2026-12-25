// A seeded walk over a real ProtectedProject and a real .git/hooks beneath this program's own working directory; what is
// on the disk after every step is checked by TLC against app/engine/models/EngineProtectedPaths.tla.
#include "app/engine/protected_paths.h"
#include "core/tests/walk.h"

#include <array>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "left") return 1;
    walk::Random random(args.seed);
    const fs::path dir = fs::current_path() / ("protected_walk_" + std::to_string(args.seed) + args.faulty);
    const fs::path hooks = dir / ".git" / "hooks";
    auto make = [&](const std::string& v) {
        fs::remove_all(hooks);
        if (v == "gone") return;
        fs::create_directories(hooks);
        std::ofstream(hooks / "pre-commit") << v;
    };
    fs::remove_all(dir);
    make("good");
    auto file = [&]() -> std::string {
        if (!fs::exists(hooks)) return "gone";
        std::ostringstream text;
        text << std::ifstream(hooks / "pre-commit").rdbuf();
        return text.str();
    };
    using nexus::app::engine::ProtectedProject;
    const auto project = std::make_shared<ProtectedProject>(dir.string());
    std::array<std::unique_ptr<ProtectedProject::Hold>, 4> holds;
    const std::atomic<bool> cancel{false};
    std::array<bool, 4> inside{};
    bool said = false, corrupted = false;
    std::vector<std::string> records;
    auto emit = [&](const std::string& op, unsigned run) {
        std::string now = file();
        if (args.faulty == "left" && op == "leave" && said) {
            now = "bad";
            corrupted = true;
        }
        records.push_back("[op |-> \"" + op + "\", run |-> " + std::to_string(run) + ", file |-> \"" + now + "\", said |-> " +
                          walk::boolean(said) + "]");
    };
    emit("start", 0);
    while (static_cast<int>(records.size()) <= args.steps) {
        const unsigned r = 1 + random.below(3);
        if (!inside[r]) {
            holds[r] = ProtectedProject::hold(project, cancel);
            if (!holds[r]) return 1;
            inside[r] = true;
            emit("enter", r);
        } else if (random.below(2) == 0) {
            static const char* const kValues[] = {"good", "bad", "gone"};
            make(kValues[random.below(3)]);
            emit("change", r);
        } else {
            const bool others = inside[1] + inside[2] + inside[3] > 1;
            const bool stopped = random.below(2) == 0;
            said = !holds[r]->leave(stopped ? nullptr : &cancel).empty();
            holds[r].reset();
            inside[r] = false;
            emit(stopped && others ? "stopped" : "leave", r);
        }
    }
    fs::remove_all(dir);
    if (!args.faulty.empty() && !corrupted) return 1;
    return walk::write(args.out, "EngineProtectedPathsTraceData", records, "") ? 0 : 1;
}
