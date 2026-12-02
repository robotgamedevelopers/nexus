// Functional tests of the kept drafts' file (tab_order.h KeptDraftsStore, fileKeptDraftsStore): the real file and its
// lock, in a directory of the test's own, with windows as main.cpp makes them (the drafts for the window's server read
// at launch into its AIStrip, each change of a take handed to the store through a StoreWriter).
//
//   nexus_kept_drafts_functional <dir> <case>
//
// The cases: two_windows (two windows of one server keep drafts, one of them for the same AI, and neither loses the
// other's; a third gets both back, and the window that gave back only its own leaves the rest), two_servers (a draft
// kept on one server is not given to an AI of the same name on another), and racing (processes changing the file at
// once, each through the lock: every draft each kept is there at the end). Each checks, on macOS and Linux, that the file
// and its lock are 0600 (on Windows they take the profile's permissions). The racing processes are forks on macOS and
// Linux, and on Windows this program again, started as `nexus_kept_drafts_functional <dir> racer <n>`. On Linux, durable (a change of the file synced with its name: the directory that holds it synced after the
// rename), under tests/fs_fault_shim.c, which notes each directory synced in NEXUS_SHIM_DIR_SYNCS.

#if defined(_WIN32)
#include <process.h>
#else
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "model.h"
#include "sync/client.h"
#include "sync/ai_strip.h"
#include "sync/sessions.h"
#include "tab_order.h"

namespace {

using namespace nexus;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

sync::Sessions list(const std::vector<std::string>& names) {
    sync::Sessions s;
    std::vector<sync::ServerAI> ais;
    for (const std::string& n : names) {
        ais.push_back(sync::ServerAI{n});
    }
    s.setAIs(std::move(ais));
    return s;
}

// One window linked to `server`, as main.cpp and FrameHost::takeAIs make it.
struct Window {
    std::string server;
    StoreWriter writer;
    KeptDraftsStore store;
    Model model{{}};
    sync::AIStrip strip;

    Window(const std::string& path, std::string on) : server(std::move(on)) {
        store = writer.wrap(fileKeptDraftsStore(path));
        bool readable = false;
        std::string warning;
        sync::KeptDrafts kept = loadKeptDrafts(store, server, &readable, &warning);
        CHECK(readable && warning.empty());
        strip = sync::AIStrip({}, std::string(), std::move(kept));
    }

    void take(const std::vector<std::string>& names) {
        sync::StripTake t = strip.take(model, list(names));
        if (t.keptChanged) {
            std::string error;
            CHECK(saveKeptChange(store, KeptChange{server, std::move(t.put), std::move(t.taken)}, &error));
        }
        writer.flush();
    }

    std::size_t tabOf(const std::string& name) const {
        for (std::size_t i = 0; i < model.tab_count(); ++i) {
            if (model.tab(i).name == name) {
                return i;
            }
        }
        return model.tab_count();
    }

    void type(const std::string& name, const std::string& text) { CHECK(model.set_draft(tabOf(name), text)); }

    std::string draft(const std::string& name) const {
        const std::size_t i = tabOf(name);
        return i < model.tab_count() ? model.tab(i).draft : std::string("(no tab)");
    }
};

// The file as it is now, read without the lock (a rename never shows half of one).
KeptFile fileOf(const std::string& path) {
    KeptFile file;
    std::string error;
    CHECK(fileKeptDraftsStore(path).read(&file, &error));
    return file;
}

// The draft `file` keeps for `server` and `name`, or "(none)".
std::string kept(const KeptFile& file, const std::string& server, const std::string& name) {
    const auto at = file.find({server, name});
    return at == file.end() ? std::string("(none)") : at->second;
}

#if defined(_WIN32)
// On Windows the files take the permissions of the directory that holds them (the user's profile, for the window's
// home); both are there.
void privateFiles(const std::string& dir) {
    CHECK(std::filesystem::is_regular_file(dir + "/kept-drafts.txt"));
    CHECK(std::filesystem::is_regular_file(dir + "/kept-drafts.lock"));
}
#else
int modeOf(const std::string& path) {
    struct stat st {};
    return ::lstat(path.c_str(), &st) == 0 ? static_cast<int>(st.st_mode & 0777) : -1;
}

void privateFiles(const std::string& dir) {
    CHECK(modeOf(dir + "/kept-drafts.txt") == 0600);
    CHECK(modeOf(dir + "/kept-drafts.lock") == 0600);
}
#endif

void twoWindows(const std::string& dir) {
    const std::string path = dir + "/kept-drafts.txt";
    Window a(path, "studio");
    Window b(path, "studio");
    a.take({"ada", "bo", "cy"});
    b.take({"ada", "bo", "cy"});
    a.type("bo", "A typed to bo");
    b.type("cy", "B typed to cy");
    b.type("bo", "B typed to bo");
    a.take({"ada"});
    KeptFile file = fileOf(path);
    CHECK(file.size() == 1 && kept(file, "studio", "bo") == "A typed to bo");
    // B's change is merged into the file A changed: A's draft for bo is joined, not written over.
    b.take({"ada"});
    file = fileOf(path);
    CHECK(file.size() == 2);
    CHECK(kept(file, "studio", "bo") == "A typed to bo\n\nB typed to bo");
    CHECK(kept(file, "studio", "cy") == "B typed to cy");
    privateFiles(dir);
    // A third window, launched now, gets both back when the AIs return, and gives them back to the file's no more.
    Window c(path, "studio");
    c.take({"ada", "bo", "cy"});
    CHECK(c.draft("bo") == "A typed to bo\n\nB typed to bo" && c.draft("cy") == "B typed to cy");
    CHECK(fileOf(path).empty());
    // B, which kept only its own, gives back what it holds, and the file is not changed by it.
    b.take({"ada", "bo", "cy"});
    CHECK(b.draft("bo") == "B typed to bo" && b.draft("cy") == "B typed to cy");
    CHECK(fileOf(path).empty());
    // A draft kept while another window holds an older one for the same AI: the older one, given back, takes only
    // itself (the file then holds the newer).
    a.type("ada", "A to ada");
    a.take({});
    Window d(path, "studio");      // reads "A to ada"
    b.type("ada", "B to ada");
    b.take({});
    CHECK(kept(fileOf(path), "studio", "ada") == "A to ada\n\nB to ada");
    d.take({"ada"});
    CHECK(d.draft("ada") == "A to ada");
    CHECK(kept(fileOf(path), "studio", "ada") == "A to ada\n\nB to ada");
    privateFiles(dir);
}

void twoServers(const std::string& dir) {
    const std::string path = dir + "/kept-drafts.txt";
    {
        Window studio(path, "studio");
        studio.take({"ada", "bo"});
        studio.type("ada", "for studio's ada");
        studio.take({"bo"});
    }
    // A window of another server with an AI of the same name: nothing of studio's is given to it, or taken.
    {
        Window mini(path, "me@mini");
        mini.take({"ada"});
        CHECK(mini.draft("ada").empty());
        mini.type("ada", "for mini's ada");
        mini.take({});
    }
    KeptFile file = fileOf(path);
    CHECK(file.size() == 2 && kept(file, "studio", "ada") == "for studio's ada");
    CHECK(kept(file, "me@mini", "ada") == "for mini's ada");
    Window studio(path, "studio");
    studio.take({"ada"});
    CHECK(studio.draft("ada") == "for studio's ada");
    file = fileOf(path);
    CHECK(file.size() == 1 && kept(file, "me@mini", "ada") == "for mini's ada");
    privateFiles(dir);
}

constexpr int kRacers = 4;
constexpr int kRacerChanges = 40;

// One racing process's changes: kRacerChanges drafts of its own, each a change of the file through the lock. The
// number of changes that failed.
int race(const std::string& path, int p) {
    const KeptDraftsStore store = fileKeptDraftsStore(path);
    int bad = 0;
    for (int i = 0; i < kRacerChanges; ++i) {
        std::string error;
        const std::string name = "p" + std::to_string(p) + "n" + std::to_string(i);
        if (!saveKeptChange(store, KeptChange{"studio", {{name, "draft " + name}}, {}}, &error)) {
            std::fprintf(stderr, "racing: %s\n", error.c_str());
            ++bad;
        }
    }
    return bad;
}

// Processes changing the file at once: each keeps its own drafts, one change at a time, through the lock.
void racing(const std::string& dir, const char* self) {
    const std::string path = dir + "/kept-drafts.txt";
#if defined(_WIN32)
    std::vector<intptr_t> children;
    const std::string quotedSelf = "\"" + std::string(self) + "\"";
    const std::string quotedDir = "\"" + dir + "\"";
    for (int p = 0; p < kRacers; ++p) {
        const std::string number = std::to_string(p);
        const char* args[] = {quotedSelf.c_str(), quotedDir.c_str(), "racer", number.c_str(), nullptr};
        const intptr_t child = _spawnv(_P_NOWAIT, self, args);
        CHECK(child != -1);
        if (child != -1) {
            children.push_back(child);
        }
    }
    for (intptr_t child : children) {
        int status = -1;
        CHECK(_cwait(&status, child, 0) == child && status == 0);
    }
#else
    (void)self;
    std::vector<pid_t> children;
    for (int p = 0; p < kRacers; ++p) {
        const pid_t pid = ::fork();
        if (pid == 0) {
            std::_Exit(race(path, p) == 0 ? 0 : 1);
        }
        CHECK(pid > 0);
        children.push_back(pid);
    }
    for (pid_t pid : children) {
        int status = 0;
        CHECK(::waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
#endif
    const KeptFile file = fileOf(path);
    CHECK(file.size() == static_cast<std::size_t>(kRacers * kRacerChanges));
    for (int p = 0; p < kRacers; ++p) {
        for (int i = 0; i < kRacerChanges; ++i) {
            const std::string name = "p" + std::to_string(p) + "n" + std::to_string(i);
            const auto at = file.find({"studio", name});
            CHECK(at != file.end() && at->second == "draft " + name);
        }
    }
    privateFiles(dir);
}

#if !defined(_WIN32)
// A change of the file survives a power loss with its name: the directory that holds the file is synced after the
// rename that puts the new file in place.
void durable(const std::string& dir) {
    const char* log = std::getenv("NEXUS_SHIM_DIR_SYNCS");
    CHECK(log != nullptr);
    if (log == nullptr) {
        return;
    }
    std::filesystem::remove(log);
    std::string error;
    CHECK(fileKeptDraftsStore(dir + "/kept-drafts.txt").update(KeptChange{"studio", {{"ada", "half a thought"}}, {}},
                                                               &error));
    CHECK(kept(fileOf(dir + "/kept-drafts.txt"), "studio", "ada") == "half a thought");
    struct stat st{};
    CHECK(::stat(dir.c_str(), &st) == 0);
    const std::string want = std::to_string(static_cast<unsigned long long>(st.st_dev)) + " " +
        std::to_string(static_cast<unsigned long long>(st.st_ino));
    std::ifstream in(log);
    bool synced = false;
    for (std::string line; std::getline(in, line);) {
        synced = synced || line == want;
    }
    CHECK(synced);
}
#endif

} // namespace

int main(int argc, char** argv) {
    if (argc == 4 && std::string(argv[2]) == "racer") {
        return race(std::string(argv[1]) + "/kept-drafts.txt", std::atoi(argv[3])) == 0 ? 0 : 1;
    }
    if (argc != 3) {
        std::fprintf(stderr, "usage: nexus_kept_drafts_functional <dir> <case>\n");
        return 2;
    }
    const std::string dir = argv[1];
    const std::string name = argv[2];
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    if (name == "two_windows") {
        twoWindows(dir);
    } else if (name == "two_servers") {
        twoServers(dir);
    } else if (name == "racing") {
        racing(dir, argv[0]);
#if !defined(_WIN32)
    } else if (name == "durable") {
        durable(dir);
#endif
    } else {
        std::fprintf(stderr, "nexus_kept_drafts_functional: no case %s\n", name.c_str());
        return 2;
    }
    if (failures == 0) {
        std::filesystem::remove_all(dir);
    }
    return failures == 0 ? 0 : 1;
}
