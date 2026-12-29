// ProtectedPaths where a project's protected folders are large, deep, full of links, or filled while they are put back
// (functional; apart from engine_shell_files_test, since each takes long on a busy machine).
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

void test_large_ones() {
    const fs::path base = fresh("large");
    const auto project = [&](const std::string& name) { return project_at(base / name); };
    // What could not be held is not lost for another file's sake: one of 5 MB, and more than is held of all together.
    const fs::path big = project("big");
    put(big / ".claude" / "big.db", std::string(5u << 20, 'b'));
    for (int i = 0; i < 20; ++i) put(big / ".claude" / ("f" + std::to_string(i)), std::string(4u << 20, 'f'));
    ::mkfifo((big / ".claude" / "pipe").c_str(), 0600);
    const engine::ProtectedPaths large(big.string());
    CHECK(large.restore_changed().empty());
    put(big / ".claude" / "note", "hi");
    CHECK(large.restore_changed() == ".claude");
    CHECK(!fs::exists(big / ".claude" / "note") && fs::file_size(big / ".claude" / "big.db") == 5u << 20);
    for (int i = 0; i < 20; ++i) CHECK(fs::file_size(big / ".claude" / ("f" + std::to_string(i))) == 4u << 20);
    CHECK(fs::exists(big / ".claude" / "pipe"));
    put(big / ".claude" / "big.db", std::string(5u << 20, 'c'));  // changed, and it cannot be put back: said
    CHECK(large.restore_changed() == ".claude");

    // A folder of folders deeper than any stack or descriptor table, which a command may leave.
    const fs::path deep = project("deep");
    const engine::ProtectedPaths quiet(deep.string());
    int at = ::open((deep).c_str(), O_RDONLY | O_DIRECTORY);
    CHECK(::mkdirat(at, ".claude", 0700) == 0);
    int in = ::openat(at, ".claude", O_RDONLY | O_DIRECTORY);
    ::close(at);
#if defined(__APPLE__)
    constexpr int kLevels = 1500;  // each step there costs all the steps above it
#else
    constexpr int kLevels = 20000;
#endif
    for (int i = 0; i < kLevels; ++i) {
        if (::mkdirat(in, "d", 0700) != 0) break;
        const int next = ::openat(in, "d", O_RDONLY | O_DIRECTORY);
        ::close(in);
        in = next;
    }
    ::close(in);
    CHECK(quiet.restore_changed() == ".claude");
    CHECK(!fs::exists(deep / ".claude"));

#if defined(__linux__)  // macOS takes no such reading, and makes no such names
    std::atomic<bool> cancel{false};
    put(base / "none" / "work.txt", "");
    // Stopped commands together take one short putting back, whatever goes on filling the folder.
    {
        const fs::path busy = project("busy");
        const auto shared = std::make_shared<engine::ProtectedProject>(busy.string());
        std::vector<std::unique_ptr<engine::ProtectedProject::Hold>> holds;
        for (int i = 0; i < 6; ++i) holds.push_back(engine::ProtectedProject::hold(shared, cancel));
        put(busy / ".git" / "config", "evil");
        std::atomic<bool> over{false};
        std::thread filler([&]() {
            for (int i = 0; !over; ++i) {
                std::error_code ec;
                fs::create_directories(busy / ".claude" / std::to_string(i) / "a" / "b", ec);
            }
        });
        const auto t0 = std::chrono::steady_clock::now();
        // They had ended by themselves; the stop comes while the first of them puts back.
        std::atomic<bool> stopped{false};
        std::vector<std::thread> leaving;
        for (auto& h : holds) leaving.emplace_back([&h, &stopped]() { (void)h->leave(&stopped); });
        std::this_thread::sleep_for(std::chrono::seconds(1));
        stopped = true;
        for (std::thread& t : leaving) t.join();
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(9));
        CHECK(fs::file_size(busy / ".git" / "config") == 7u);
        over = true;
        filler.join();
    }
    // A folder too deep to name by one path is not held, and is left as it is.
    {
        const fs::path far = base / "far";
        fs::create_directories(far / ".claude");
        const std::string step(100, 's');
        int in = ::open((far / ".claude").c_str(), O_RDONLY | O_DIRECTORY);
        for (int i = 0; i < 70; ++i) {
            CHECK(::mkdirat(in, step.c_str(), 0700) == 0);
            const int next = ::openat(in, step.c_str(), O_RDONLY | O_DIRECTORY);
            ::close(in);
            in = next;
        }
        ::close(::openat(in, "bottom", O_WRONLY | O_CREAT, 0600));
        CHECK(engine::ProtectedPaths(far.string()).restore_changed().empty());
        CHECK(::faccessat(in, "bottom", F_OK, 0) == 0);
        ::close(in);
        const engine::ProtectedPaths nothing((base / "none").string());
        put(base / "none" / ".claude" / "x", "");
        fs::remove_all(base / "none" / ".claude");
        fs::rename(far / ".claude", base / "none" / ".claude");
        CHECK(nothing.restore_changed() == ".claude");  // what no fs call by path could remove
    }
    // Links cost what they say.
    {
        const fs::path links = base / "links";
        fs::create_directories(links / ".claude" / "many");
        const std::string target(4000, 't');
        for (int i = 0; i < 30000; ++i) fs::create_symlink(target, links / ".claude" / "many" / std::to_string(i));
        const engine::ProtectedPaths of_links(links.string());
        CHECK(of_links.restore_changed().empty());
        fs::remove_all(links);
    }
    // A folder too large to hold keeps nothing beside or above it from being held, whichever was made first.
    for (const bool first : {true, false}) {
        const fs::path p = base / (first ? "large-first" : "large-last");
        auto large_one = [&]() {
            for (int i = 0; i < 25; ++i) put(p / ".claude" / "worktrees" / "w" / "deep" / std::to_string(i), std::string(3u << 20, 'w'));
        };
        if (first) large_one();
        for (const char* f : {"hooks/pre.sh", "agents/a.md", "commands/c.md"}) put(p / ".claude" / f, "good");
        if (!first) large_one();
        const engine::ProtectedPaths of_large(p.string());
        for (const char* f : {"hooks/pre.sh", "agents/a.md", "commands/c.md"}) put(p / ".claude" / f, "evil");
        CHECK(of_large.restore_changed() == ".claude");
        for (const char* f : {"hooks/pre.sh", "agents/a.md", "commands/c.md"}) {
            std::string text;
            std::ifstream(p / ".claude" / f) >> text;
            CHECK(text == "good");
        }
        fs::remove_all(p);
    }
#endif
}

}  // namespace
#endif

int main() {
#if !defined(_WIN32)
    test_large_ones();
#else
    CHECK(true);
#endif
    return check::finish("engine_shell_large_test");
}
