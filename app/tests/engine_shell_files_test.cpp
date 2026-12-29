// What a project_shell run does on the disk and to processes, apart from any engine (functional: real files beneath
// its own working directory, real processes it starts itself):
//   ProtectedPaths: every one a command changed is put back, whatever it made of them, and nothing is written through a
//     link the command left; a tree of any depth is removed.
//   end_descendants: a program's children, one that left its group and one that forks as fast as it can all end.
//   toolchain_reads, shell_path_from, login_shell_path: v1's cases (drivers/rpc/test_project_tools.py RoomEnvironment).
//   antigravity_reads: v1's cases (AntigravityGrants).
#include "app/engine/process_tree.h"
#include "app/engine/project_shell.h"
#include "app/engine/protected_paths.h"
#include "app/engine/shell_setup.h"
#include "app/engine/sign_in_runner.h"
#include "core/tests/check.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;

fs::path fresh(const std::string& name) {
    const fs::path dir = fs::current_path() / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return fs::canonical(dir);
}

void put(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
}

// Every name beneath `dir`, with its kind, mode and content.
std::map<std::string, std::string> picture(const fs::path& dir) {
    std::map<std::string, std::string> out;
    for (const auto& e : fs::recursive_directory_iterator(dir)) {
        struct stat st{};
        ::lstat(e.path().c_str(), &st);
        std::ostringstream text;
        text << std::oct << st.st_mode << " ";
        if (S_ISLNK(st.st_mode)) text << fs::read_symlink(e.path()).string();
        if (S_ISREG(st.st_mode)) text << std::ifstream(e.path(), std::ios::binary).rdbuf();
        out[e.path().lexically_relative(dir).string()] = text.str();
    }
    return out;
}

void test_protected_paths() {
    const fs::path base = fresh("protected");
    const fs::path outside = base / "outside";
    put(outside / "hooks" / "keep", "the server's own\n");
    auto project = [&](const std::string& name) {
        const fs::path p = base / name;
        put(p / ".git" / "config", "[core]\n");
        put(p / ".git" / "hooks" / "pre-commit", "#!/bin/sh\nexit 0\n");
        ::chmod((p / ".git" / "hooks" / "pre-commit").c_str(), 0755);
        put(p / ".git" / "hooks" / "deep" / "er" / "x", "x");
        fs::create_symlink("pre-commit", p / ".git" / "hooks" / "also");
        put(p / ".mcp.json", "{}");
        put(p / "work.txt", "the AI's");
        return p;
    };
    const auto outside_before = picture(outside);
    using Act = std::function<void(const fs::path&)>;
    const std::vector<std::pair<std::string, Act>> changes = {
        {".git/config", [](const fs::path& p) { put(p / ".git" / "config", "[alias] x = !sh\n"); }},
        {".git/config", [](const fs::path& p) { fs::remove(p / ".git" / "config"); fs::create_directories(p / ".git" / "config" / "d"); }},
        {".git/hooks", [](const fs::path& p) { put(p / ".git" / "hooks" / "post-checkout", "evil"); }},
        {".git/hooks", [](const fs::path& p) { ::chmod((p / ".git" / "hooks" / "pre-commit").c_str(), 0644); }},
        {".git/hooks", [](const fs::path& p) { fs::remove_all(p / ".git" / "hooks"); }},
        {".git/hooks", [&](const fs::path& p) { fs::remove_all(p / ".git" / "hooks"); fs::create_symlink(outside / "hooks", p / ".git" / "hooks"); }},
        {".git/hooks", [](const fs::path& p) { fs::remove(p / ".git" / "hooks" / "also"); ::mkfifo((p / ".git" / "hooks" / "also").c_str(), 0600); }},
        {".git/commondir", [](const fs::path& p) { put(p / ".git" / "commondir", "../elsewhere"); }},
        {".mcp.json", [](const fs::path& p) { fs::remove(p / ".mcp.json"); fs::create_symlink("/etc/passwd", p / ".mcp.json"); }},
        {".claude", [](const fs::path& p) { put(p / ".claude" / "settings.json", "{\"hooks\":1}"); }},
        // Several at once: v1 put back only the one it named.
        {".git/hooks", [](const fs::path& p) {
             put(p / ".git" / "hooks" / "pre-commit", "evil");
             put(p / ".git" / "config", "evil");
             put(p / ".claude" / "x", "evil");
         }},
    };
    int n = 0;
    for (const auto& [name, act] : changes) {
        const fs::path p = project("p" + std::to_string(++n));
        CHECK(engine::protected_path_that_is_a_link(p.string()).empty());
        const auto before = picture(p);
        const engine::ProtectedPaths was(p.string());
        CHECK(was.restore_changed().empty());
        put(p / "work.txt", "changed, as it may be");
        CHECK(was.restore_changed().empty());
        put(p / "work.txt", "the AI's");
        act(p);
        const std::string said = was.restore_changed();
        CHECK(said == name);
        const auto after = picture(p);
        CHECK(after == before);
        if (said != name || after != before) std::fprintf(stderr, "  change %d (%s): said '%s'\n", n, name.c_str(), said.c_str());
        CHECK(was.restore_changed().empty());
    }
    CHECK(picture(outside) == outside_before);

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

    // .git itself swapped for a link to a folder of the server's: nothing is written there, and .git is a folder again.
    const fs::path p = project("swapped");
    const engine::ProtectedPaths was(p.string());
    fs::rename(p / ".git", p / "moved");
    fs::create_symlink(outside, p / ".git");
    CHECK(was.restore_changed() == ".git");
    CHECK(picture(outside) == outside_before);
    CHECK(!fs::is_symlink(p / ".git") && fs::exists(p / ".git" / "hooks" / "pre-commit"));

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

    // A worktree's .git is a file: nothing beneath it is there, and that is no change.
    const fs::path tree = base / "worktree";
    put(tree / ".git", "gitdir: ../p1/.git/worktrees/t\n");
    const engine::ProtectedPaths of_tree(tree.string());
    CHECK(of_tree.restore_changed().empty());
    put(tree / ".git", "gitdir: evil\n");
    CHECK(of_tree.restore_changed() == ".git" && fs::file_size(tree / ".git") == 31u);
    // Where there was none, a file that names a repository of the AI's own does not stay; a folder may.
    const fs::path none = base / "none";
    put(none / "work.txt", "");
    const engine::ProtectedPaths of_none(none.string());
    put(none / ".git", "gitdir: evil\n");
    CHECK(of_none.restore_changed() == ".git" && !fs::exists(none / ".git"));
    fs::create_directories(none / ".git" / "objects");
    CHECK(of_none.restore_changed().empty() && fs::exists(none / ".git" / "objects"));
#if defined(__linux__)  // macOS takes no such reading, and makes no such names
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
#endif
    // One told to stop, stops, and the next goes on.
    const auto held = std::make_shared<engine::ProtectedProject>(none.string());
    std::atomic<bool> cancel{true};
    CHECK(engine::ProtectedProject::hold(held, cancel) == nullptr);
    // A command refused before it began lets go: what the person changes afterwards is theirs.
    cancel = false;
    CHECK(engine::ProtectedProject::hold(held, cancel) != nullptr);
    put(none / ".git" / "config", "the person's");
    CHECK(engine::ProtectedProject::hold(held, cancel)->leave(&cancel).empty());
    CHECK(fs::file_size(none / ".git" / "config") == 12u);
#if defined(__linux__)  // macOS takes no such reading, and makes no such names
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
    fs::remove(tree / ".git");
    fs::create_symlink(outside, tree / ".git");
    CHECK(engine::protected_path_that_is_a_link(tree.string()) == ".git");
#endif
}

bool gone(pid_t pid) { return ::kill(pid, 0) != 0 && errno == ESRCH; }

void test_end_descendants() {
    const fs::path dir = fresh("tree");
    const pid_t leader = ::fork();
    if (leader == 0) {
        ::setpgid(0, 0);
        ::execl("/bin/sh", "sh", "-c",
                "cd \"$0\"; sleep 777 & echo $! > a; (perl -e 'setpgrp(0,0); exec \"sleep\",\"777\"' & echo $! > b; wait) & "
                "(while :; do sleep 0.01 & done) & echo $! > c; wait",
                dir.c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
    auto read = [&](const char* name) {
        long v = 0;
        std::ifstream(dir / name) >> v;
        return static_cast<pid_t>(v);
    };
    for (int i = 0; i < 1000 && (read("a") == 0 || read("b") == 0 || read("c") == 0); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const std::vector<pid_t> all = {read("a"), read("b"), read("c")};
    for (const pid_t p : all) CHECK(p > 1 && !gone(p));
    CHECK(engine::end_descendants(leader) >= 3);
    int status = 0;
    ::kill(-leader, SIGKILL);
    ::kill(leader, SIGKILL);
    CHECK(::waitpid(leader, &status, 0) == leader);
    bool ended = false;
    for (int i = 0; i < 500 && !ended; ++i) {
        ended = true;
        for (const pid_t p : all) ended = ended && gone(p);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(ended);
    std::vector<engine::ProcessId> table;
    CHECK(engine::read_process_ids(table) && !table.empty());
    CHECK(engine::descendants_of(table, leader).empty());
    // A table that names a process its own ancestor is read to its end.
    CHECK(engine::descendants_of({{2, 3, 0}, {3, 2, 0}, {4, 3, 0}}, 2).size() == 2);
}

void test_the_path_and_its_reads() {
    const std::string system = engine::kShellSystemPath;
    CHECK(engine::shell_path_from("noise\nnexus-room-path:/a/bin:.:rel:/a/bin:/usr/bin") ==
          "/a/bin:/usr/bin:/opt/homebrew/bin:/usr/local/bin:/bin:/usr/sbin:/sbin");
    CHECK(engine::shell_path_from("nothing said") == system);
    const fs::path dir = fresh("path");
    std::atomic<bool> cancel{false};
    put(dir / "shell", "#!/bin/sh\necho hello\nPATH=/mine/bin:$PATH\nexport PATH\nexec /bin/sh \"$@\"\n");
    ::chmod((dir / "shell").c_str(), 0755);
    CHECK(engine::login_shell_path((dir / "shell").string(), dir.string(), "pat", cancel).compare(0, 10, "/mine/bin:") == 0);
    CHECK(engine::login_shell_path("sh", dir.string(), "pat", cancel).empty());
    CHECK(engine::login_shell_path((dir / "none").string(), dir.string(), "pat", cancel).empty());
    // A startup that leaves a program holding its output does not hold this.
    put(dir / "holds", "#!/bin/sh\nsleep 600 &\nexec /bin/sh \"$@\"\n");
    ::chmod((dir / "holds").c_str(), 0755);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(engine::login_shell_path((dir / "holds").string(), dir.string(), "pat", cancel) == system);
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(9));
    // As a login shell, for a server that no shell started: its startup is the one a terminal has. One that never ends is
    // left after the time it is given, with nothing.
    put(dir / "login", "#!/bin/sh\n[ \"$1\" = -l ] || exit 3\nshift\nPATH=/of/the/login:$PATH\nexport PATH\nexec /bin/sh \"$@\"\n");
    ::chmod((dir / "login").c_str(), 0755);
    CHECK(engine::login_shell_path((dir / "login").string(), dir.string(), "pat", cancel, 5000, true)
              .compare(0, 14, "/of/the/login:") == 0);
    put(dir / "hangs", "#!/bin/sh\nsleep 600\n");
    ::chmod((dir / "hangs").c_str(), 0755);
    const auto t1 = std::chrono::steady_clock::now();
    CHECK(engine::login_shell_path((dir / "hangs").string(), dir.string(), "pat", cancel, 500, true).empty());
    CHECK(std::chrono::steady_clock::now() - t1 < std::chrono::seconds(8));

    // A provider's sign-in program finds what the server's PATH has, but for a place its wall does not let it read.
    const auto login = engine::vendor_login(nexus::app::drivers::Harness::Codex, nexus::app::signin::LoginJob::How::Vendor,
                                            nexus::app::signin::LoginJob::Step::SignIn, false, "/usr/lib/codex/bin/codex", "/stage", "",
                                            {{"USER", "pat"}, {"PATH", "/home/pat/sdk/bin:/usr/local/bin:/usr/bin"}});
    CHECK(login.has_value());
    CHECK(login->env.at("PATH") == "/stage/bin:/usr/lib/codex/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin");

    engine::ShellPath fixed("/only/bin");
    CHECK(fixed.get(cancel) == "/only/bin");

    put(dir / "sdk" / "go1.26" / "bin" / "go", "");
    put(dir / "sdk" / "dotnet-10" / "dotnet", "");
    put(dir / "elsewhere" / "tool" / "bin" / "tool", "");
    put(dir / "private" / "bin" / "x", "");
    fs::create_directories(dir / "sdk" / "bin");
    fs::create_symlink(dir / "sdk" / "go1.26" / "bin" / "go", dir / "sdk" / "bin" / "go");
    fs::create_symlink(dir / "sdk" / "dotnet-10" / "dotnet", dir / "sdk" / "bin" / "dotnet");
    fs::create_symlink(dir / "elsewhere" / "tool" / "bin" / "tool", dir / "sdk" / "bin" / "tool");
    fs::create_symlink(dir / "private" / "bin" / "x", dir / "sdk" / "bin" / "x");
    fs::create_symlink(dir / "nowhere", dir / "sdk" / "bin" / "broken");
    const std::string secret = (dir / "private").string();
    const auto reads = engine::toolchain_reads((dir / "sdk" / "bin").string() + ":rel:/usr/bin:" + (dir / "no").string(),
                                               {"/usr", "/bin"}, [&](const std::string& d) { return d != secret; });
    CHECK(reads == (std::vector<std::string>{(dir / "sdk" / "bin").string(), (dir / "sdk" / "dotnet-10").string(),
                                             (dir / "sdk" / "go1.26").string(), (dir / "elsewhere" / "tool").string()}));
    CHECK(engine::with_developer_bin("/a:/usr/bin:/bin", (dir / "none").string()) == "/a:/usr/bin:/bin");
    fs::create_directories(dir / "dev" / "usr" / "bin");
    CHECK(engine::with_developer_bin("/a:/usr/bin:/bin", (dir / "dev").string()) ==
          "/a:" + (dir / "dev" / "usr" / "bin").string() + ":/usr/bin:/bin");
}

void test_antigravity_reads() {
    const fs::path state = fresh("agy");
    const std::string id = "0a1b2c3d-0a1b-0a1b-0a1b-0a1b2c3d4e5f", other = "1a1b2c3d-0a1b-0a1b-0a1b-0a1b2c3d4e5f";
    const fs::path home = state / "harness" / "antigravity" / "emma";
    const fs::path data = home / ".gemini" / "antigravity-cli";
    auto reads = [&](const std::string& conversation) {
        return engine::antigravity_reads(home.string(), conversation, state.string());
    };
    CHECK(reads(id).empty());
    fs::create_directories(data / "brain" / id);
    fs::create_directories(data / "brain" / other);
    CHECK(reads(id) == std::vector<std::string>{(data / "brain" / id).string()});
    fs::create_directories(data / "mcp" / "nexus_project");
    CHECK(reads(id) == (std::vector<std::string>{(data / "mcp" / "nexus_project").string(), (data / "brain" / id).string()}));
    for (const std::string& bad : {std::string(), std::string(".."), id + "/..", "0A1B2C3D" + id.substr(8), id.substr(1)}) {
        CHECK(reads(bad).empty());
    }
    fs::remove(data / "brain" / id);
    fs::create_symlink(data / "brain" / other, data / "brain" / id);
    CHECK(reads(id) == std::vector<std::string>{(data / "mcp" / "nexus_project").string()});
    CHECK(engine::antigravity_reads((state / "elsewhere").string(), other, state.string()).empty());
    const fs::path second = state / "harness-accounts" / "antigravity" / "emma" / "spare";      // a further account's home
    fs::create_directories(second / ".gemini/antigravity-cli/brain" / id);
    CHECK(engine::antigravity_reads(second.string(), id, state.string()) ==
          std::vector<std::string>{(second / ".gemini/antigravity-cli/brain" / id).string()});
}

}  // namespace
#endif

int main() {
#if !defined(_WIN32)
    test_protected_paths();
    test_end_descendants();
    test_the_path_and_its_reads();
    test_antigravity_reads();
#else
    CHECK(true);
#endif
    return check::finish("engine_shell_files_test");
}
