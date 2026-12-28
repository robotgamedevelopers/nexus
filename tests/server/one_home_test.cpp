// One home (src/server/one_home.h, docs/one-home.md).
//   unit:        the plan `nexus-server home plan|make` follows, through a fake disk: the configuration it writes, every
//                refusal, nothing of the AI's moved or deleted; dropping an old home; what `home show` prints.
//   functional:  `nexus-server home make` on a real disk in a directory of the test's own: a home cloned from a local
//                repository, its folders made, work/ kept out of the AI's repository, ais.json's working file
//                pointing at it, the old home untouched byte for byte; `home moved`; a dry run that changes nothing.
//                Runs git (a local clone only: no network). The exclude line make adds goes only into the home's
//                own .git/info/exclude: a link planted at the home, .git, .git/info or the exclude itself, or a hard
//                link at the exclude, is refused, never followed or read, and what it points at is untouched.

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "server/config_repo.h"
#include "server/home.h"
#include "server/one_home.h"
#include "server/server.h"

using namespace nexus;
using namespace nexus::server;

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool has(const std::vector<std::string>& lines, const std::string& part) {
    for (const std::string& l : lines) {
        if (l.find(part) != std::string::npos) return true;
    }
    return false;
}

// A disk of a few paths: what is there, what is a directory, what is empty, what is a checkout, and which volume.
struct FakeDisk {
    std::set<std::string> dirs, files, checkouts, full, otherVolume;
    std::map<std::string, std::string> links;
    HomeLook look() const {
        HomeLook l;
        l.exists = [this](const std::string& p) { return dirs.contains(p) || files.contains(p) || links.contains(p); };
        l.isDirectory = [this](const std::string& p) { return dirs.contains(p); };
        l.isEmpty = [this](const std::string& p) { return dirs.contains(p) && !full.contains(p); };
        l.isCheckout = [this](const std::string& p) { return checkouts.contains(p); };
        l.resolved = [this](const std::string& p) { return links.contains(p) ? links.at(p) : p; };
        l.onHomeVolume = [this](const std::string& p) {
            for (const std::string& v : otherVolume) {
                if (p == v || p.rfind(v + "/", 0) == 0) return false;
            }
            return true;
        };
        return l;
    }
};

accounts::Registry emmaToday() {
    accounts::Registry r;
    r.accounts = {accounts::Account{"emma-pro", "codex"}};
    accounts::AI emma{"emma", {"emma-pro"}, "emma-pro"};
    emma.instances = {{"studio", "studio", "/Users/me/NexusWorkspaces/emma"}};
    r.ais = {emma};
    return r;
}

void plan() {
    FakeDisk disk;
    disk.dirs = {"/Users/me", "/Users/me/NexusWorkspaces/emma", "/Users/me/emma-working"};
    const accounts::Registry before = emmaToday();
    HomePlan p = planHome(before, "/Users/me", "studio", "emma", "", {"/Users/me/emma-working"}, disk.look());
    CHECK(p.refusals.empty());
    CHECK(p.home == "/Users/me/nexus/emma" && p.root == "/Users/me/nexus");
    CHECK((p.makeDirs == std::vector<std::string>{"/Users/me/nexus", "/Users/me/nexus/emma",
                                                  "/Users/me/nexus/emma/working-memory", "/Users/me/nexus/emma/cairns",
                                                  "/Users/me/nexus/emma/work"}));
    const accounts::AI* emma = p.after.aiNamed("emma");
    CHECK(emma->instances.size() == 1 && emma->instances[0].dir == "/Users/me/nexus/emma");
    CHECK(emma->memory == "/Users/me/nexus/emma/working-memory" && emma->cairns == "/Users/me/nexus/emma/cairns");
    CHECK((emma->oldHomes == std::vector<std::string>{"/Users/me/NexusWorkspaces/emma", "/Users/me/emma-working"}));
    CHECK(emma->accounts == before.ais[0].accounts && emma->preferred == before.ais[0].preferred);
    CHECK(has(p.steps, "nothing of emma's is moved, copied or deleted"));
    CHECK(has(p.steps, "grant emma read, never write, of its old work directory /Users/me/NexusWorkspaces/emma"));
    CHECK(has(p.changes, "AI emma's cairns nexus's own -> /Users/me/nexus/emma/cairns"));
    CHECK(p.exclude == "/work/");
    // The plan's registry is one the server takes.
    CHECK(accounts::problems(p.after).empty());

    // Made again: nothing new to grant, nothing to make that is there, the same configuration.
    FakeDisk after = disk;
    for (const std::string& d : p.makeDirs) after.dirs.insert(d);
    after.full.insert("/Users/me/nexus/emma");
    HomePlan again = planHome(p.after, "/Users/me", "studio", "emma", "", {}, after.look());
    CHECK(again.refusals.empty() && again.makeDirs.empty() && again.changes.empty());
    CHECK(again.after.ais == p.after.ais);

    // A memory it kept elsewhere (#558's "memory") stays readable as an old home; a clone goes into an empty home.
    accounts::Registry withMemory = before;
    withMemory.ais[0].memory = "/Users/me/emma-working/memory";
    HomePlan cloned = planHome(withMemory, "/Users/me", "studio", "emma", "git@github.com:me/emma.git", {},
                               disk.look());
    CHECK(cloned.refusals.empty() && cloned.clone == "git@github.com:me/emma.git");
    CHECK(has(cloned.after.aiNamed("emma")->oldHomes, "/Users/me/emma-working/memory"));
    CHECK(has(cloned.steps, "clone git@github.com:me/emma.git into /Users/me/nexus/emma"));
    CHECK(!has(cloned.makeDirs, "/Users/me/nexus/emma") || cloned.makeDirs.size() == 4);

    // No instance on this machine: one is added first, named after the machine.
    HomePlan elsewhere = planHome(before, "/Users/me", "macbook", "emma", "", {}, disk.look());
    CHECK(elsewhere.refusals.empty());
    CHECK(elsewhere.after.aiNamed("emma")->instances.size() == 2 &&
          elsewhere.after.aiNamed("emma")->instances[0].machine == "macbook" &&
          elsewhere.after.aiNamed("emma")->instances[0].dir == "/Users/me/nexus/emma");
}

// The plain case first (docs/one-home.md): an AI added with nothing but a name and an account, no seed, no repository,
// no memory or cairns named, no old homes. It gets a home at the default root, an empty memory of nexus's own, the
// per-session notes store, and nothing to read beyond its home.
void plainAI() {
    accounts::Registry r;
    r.accounts = {accounts::Account{"work", "claude"}};
    r.ais = {accounts::AI{"Claude", {"work"}, "work"}};
    CHECK(accounts::problems(r).empty());
    CHECK(aiHomeRoot("/Users/me", &r) == "/Users/me/nexus");
    CHECK(aiHomeDir("/Users/me", &r, "Claude") == "/Users/me/nexus/Claude");
    CHECK(aiCairnsDir(&r, "Claude").empty());
    CHECK(oldHomesReadable("/Users/me", &r, "Claude").empty());
    std::vector<std::string> c{"/node", "/main.js"};
    addMemory(&c, "claude", "/Users/me", &r, "Claude");
    CHECK((c == std::vector<std::string>{"/node", "/main.js", "--memory-dir", "/Users/me/.nexus/server/ais/Claude/memory"}));
    // The file it reads back is the same, with nothing seed-shaped written into it.
    const std::string text = accounts::aisText(r);
    for (const char* key : {"home_root", "cairns", "old_homes", "\"memory\""}) CHECK(text.find(key) == std::string::npos);
}

// No memory, a fresh start, no name (docs/one-home.md, for Patrick): with "memory": false at the top of ais.json, an
// AI's driver is told --no-memory, its home gets no memory directory and ais.json names none.
void noMemoryHome() {
    FakeDisk disk;
    disk.dirs = {"/Users/me"};
    accounts::Registry r;
    r.accounts = {accounts::Account{"work", "claude"}};
    r.ais = {accounts::AI{"Claude", {"work"}, "work"}};
    r.memoryDefault = false;
    std::vector<std::string> c{"/node", "/main.js"};
    addMemory(&c, "claude", "/Users/me", &r, "Claude");
    CHECK((c == std::vector<std::string>{"/node", "/main.js", "--no-memory"}));
    HomePlan p = planHome(r, "/Users/me", "studio", "Claude", "", {}, disk.look());
    CHECK(p.refusals.empty());
    CHECK(!has(p.makeDirs, "working-memory") && p.after.aiNamed("Claude")->memory.empty());
    CHECK(!p.after.memoryOn("Claude"));
    c = {"/node", "/main.js"};
    addMemory(&c, "claude", "/Users/me", &p.after, "Claude");
    CHECK((c == std::vector<std::string>{"/node", "/main.js", "--no-memory"}));
}

void refusals() {
    FakeDisk disk;
    disk.dirs = {"/Users/me", "/Volumes/nova"};
    const accounts::Registry before = emmaToday();
    auto refused = [&](const accounts::Registry& r, const std::string& repo, const std::vector<std::string>& olds,
                       const FakeDisk& d, const std::string& why) {
        const HomePlan p = planHome(r, "/Users/me", "studio", "emma", repo, olds, d.look());
        if (!has(p.refusals, why)) {
            std::fprintf(stderr, "expected a refusal with \"%s\"; got %zu\n", why.c_str(), p.refusals.size());
            for (const std::string& x : p.refusals) std::fprintf(stderr, "  %s\n", x.c_str());
            return false;
        }
        return true;
    };
    CHECK(planHome(before, "/Users/me", "studio", "nobody", "", {}, disk.look()).refusals.size() == 1);
    accounts::Registry inNexus = before;
    inNexus.homeRoot = "/Users/me/.nexus/homes";
    CHECK(refused(inNexus, "", {}, disk, "~/.nexus"));
    // On another volume, as by a link onto /Volumes: a harness there would need a privacy grant.
    FakeDisk linked = disk;
    linked.links["/Users/me/nexus"] = "/Volumes/nova/nexus";
    linked.otherVolume = {"/Volumes/nova"};
    CHECK(refused(before, "", {}, linked, "on another volume"));
    accounts::Registry inDocuments = before;
    inDocuments.homeRoot = "/Users/me/Documents/nexus";
    CHECK(refused(inDocuments, "", {}, disk, "~/Documents"));
    FakeDisk file = disk;
    file.files = {"/Users/me/nexus/emma"};
    CHECK(refused(before, "", {}, file, "is not a directory"));
    FakeDisk full = disk;
    full.dirs.insert("/Users/me/nexus/emma");
    full.full.insert("/Users/me/nexus/emma");
    CHECK(refused(before, "git@github.com:me/emma.git", {}, full, "cannot be cloned into it"));
    CHECK(refused(before, "", {"relative"}, disk, "not an absolute directory"));
    CHECK(refused(before, "", {"/Users/me/nexus/emma/old"}, disk, "inside the home"));
    CHECK(refused(before, "", {"/Users/me/nexus"}, disk, "above the home"));
    // Another AI's folder is never an old home of emma's (accounts::problems).
    accounts::Registry two = before;
    accounts::AI bea{"bea", {"emma-pro"}, "emma-pro"};
    bea.instances = {{"studio", "studio", "/Volumes/nova/ai/bea"}};
    two.ais.push_back(bea);
    CHECK(refused(two, "", {"/Volumes/nova/ai"}, disk, "which is the AI \"bea\"'s"));
}

void dropAndShow() {
    accounts::Registry r = emmaToday();
    r.ais[0].oldHomes = {"/Users/me/emma-working", "/Users/me/NexusWorkspaces/emma"};
    r.ais[0].instances[0].dir = "/Users/me/nexus/emma";
    std::string why;
    CHECK(!dropOldHome(&r, "emma", "/Users/me/elsewhere", &why) && why.find("not one of") != std::string::npos);
    CHECK(!dropOldHome(&r, "nobody", "/Users/me/emma-working", &why));
    const std::vector<std::string> shown = showHomes(r, "/Users/me", "studio", "", [](const std::string& own) {
        return own == "/Users/me/nexus/emma" ? std::string("/Users/me/emma-working\n") : std::string();
    });
    CHECK(has(shown, "home root: /Users/me/nexus (the default)"));
    CHECK(has(shown, "  home: /Users/me/nexus/emma"));
    CHECK(has(shown, "  work directory here: /Users/me/nexus/emma"));
    CHECK(!has(shown, "not in its home"));
    CHECK(has(shown, "  old home: /Users/me/emma-working (done"));
    CHECK(has(shown, "  old home: /Users/me/NexusWorkspaces/emma (read only)"));
    CHECK(dropOldHome(&r, "emma", "/Users/me/emma-working/", &why));
    CHECK((r.ais[0].oldHomes == std::vector<std::string>{"/Users/me/NexusWorkspaces/emma"}));
}

// ---- functional ----

std::string slurp(const std::string& path) {
    std::ifstream in(path);
    std::ostringstream all;
    all << in.rdbuf();
    return all.str();
}

void spit(const std::string& path, const std::string& text) {
    std::ofstream(path) << text;
}

int sh(const std::string& command) {
    return std::system(command.c_str());
}

// Every file under dir, with its bytes: what "untouched" is checked against.
std::map<std::string, std::string> tree(const std::string& dir) {
    std::map<std::string, std::string> out;
    for (const auto& e : std::filesystem::recursive_directory_iterator(dir)) {
        if (e.is_regular_file()) out[e.path().string()] = slurp(e.path().string());
    }
    return out;
}

void make() {
    char tmpl[] = "one-home-XXXXXX";
    const char* made = ::mkdtemp(tmpl);
    CHECK(made != nullptr);
    if (made == nullptr) return;
    const std::string root = std::filesystem::absolute(made).string();
    const std::string home = std::filesystem::canonical(root).string();
    Paths p;
    p.home = home;
    p.dir = home + "/.nexus/server";
    std::filesystem::create_directories(p.dir);
    // The AI's repository (a local one: no network), with an old checkout that has unpushed work in it.
    CHECK(sh("git init -q --bare '" + home + "/emma.git' && git clone -q '" + home + "/emma.git' '" + home +
             "/emma-working' 2>/dev/null && cd '" + home + "/emma-working' && git -c user.name=t -c user.email=t@t "
             "commit -q --allow-empty -m first && git push -q origin HEAD 2>/dev/null && echo unpushed > notes.md && "
             "git add notes.md && git -c user.name=t -c user.email=t@t commit -q -m unpushed && echo draft > draft.txt") == 0);
    std::filesystem::create_directories(home + "/NexusWorkspaces/emma");
    spit(home + "/NexusWorkspaces/emma/scratch.txt", "kept");
    ConfigRepo repo(p.dir + "/nexus-config");
    std::string why;
    CHECK(repo.open(&why));
    accounts::Registry r = emmaToday();
    r.ais[0].instances[0].dir = home + "/NexusWorkspaces/emma";
    CHECK(repo.keep(r, "test: emma", &why));
    const auto oldBefore = tree(home + "/emma-working");
    const auto workBefore = tree(home + "/NexusWorkspaces/emma");

    // A dry run changes nothing.
    CHECK(homeCommand(p, {"plan", "emma", "--repo", home + "/emma.git", "--old", home + "/emma-working"}, "studio") == 0);
    CHECK(!std::filesystem::exists(home + "/nexus"));
    accounts::Registry working;
    std::vector<std::string> errors;
    CHECK(repo.working(&working, &errors) && working.ais == r.ais);

    CHECK(homeCommand(p, {"make", "emma", "--repo", home + "/emma.git", "--old", home + "/emma-working"}, "studio") == 0);
    const std::string own = home + "/nexus/emma";
    CHECK(std::filesystem::exists(own + "/.git"));
    for (const char* sub : {"working-memory", "cairns", "work"}) CHECK(std::filesystem::is_directory(own + "/" + sub));
    struct stat st {};
    CHECK(::stat(own.c_str(), &st) == 0 && (st.st_mode & 0077) == 0);
    CHECK(slurp(own + "/.git/info/exclude").find("\n/work/\n") != std::string::npos);
    // work/ stays out of the AI's repository: a checkout there shows nothing in its status.
    std::filesystem::create_directories(own + "/work/project");
    spit(own + "/work/project/file", "x");
    CHECK(sh("cd '" + own + "' && test -z \"$(git status --porcelain -- work)\"") == 0);
    // ais.json's working file points at the home; the server applies it at a reload.
    CHECK(repo.working(&working, &errors));
    const accounts::AI* emma = working.aiNamed("emma");
    CHECK(emma != nullptr && emma->instances[0].dir == own && emma->memory == own + "/working-memory" &&
          emma->cairns == own + "/cairns");
    CHECK(emma != nullptr && (emma->oldHomes == std::vector<std::string>{home + "/NexusWorkspaces/emma",
                                                                        home + "/emma-working"}));
    // Nothing of the AI's moved, copied or deleted: the old homes are as they were, unpushed work and draft included.
    CHECK(tree(home + "/emma-working") == oldBefore);
    CHECK(tree(home + "/NexusWorkspaces/emma") == workBefore);
    CHECK(!std::filesystem::exists(own + "/notes.md") && !std::filesystem::exists(own + "/draft.txt"));
    // What the AI reads now, and what it lets go of: its own word, then the person's `home moved`.
    accounts::Registry applied = working;
    CHECK(oldHomesReadable(home, &applied, "emma").size() == 2);
    spit(own + "/" + kOldHomesDone, home + "/NexusWorkspaces/emma\n");
    CHECK((oldHomesReadable(home, &applied, "emma") == std::vector<std::string>{home + "/emma-working"}));
    std::vector<std::string> missing;
    accounts::Registry gone = applied;
    gone.aiNamed("emma")->oldHomes.push_back(home + "/unmounted");
    CHECK(oldHomesReadable(home, &gone, "emma", &missing).size() == 1 && missing.size() == 1);
    // A make with the edit not yet applied is refused: it would write over it.
    CHECK(homeCommand(p, {"moved", "emma", home + "/NexusWorkspaces/emma"}, "studio") == 1);
    repo.applying(true);    // as a reload applies the working files
    CHECK(repo.keep(working, "test: applied", &why));
    repo.applying(false);
    CHECK(homeCommand(p, {"moved", "emma", home + "/NexusWorkspaces/emma"}, "studio") == 0);
    CHECK(repo.working(&working, &errors) &&
          (working.aiNamed("emma")->oldHomes == std::vector<std::string>{home + "/emma-working"}));
    CHECK(tree(home + "/NexusWorkspaces/emma") == workBefore);
    std::filesystem::remove_all(root);
}

// `home make` over an existing checkout (no --repo), with what's planted in its .git: the exclude line is added to the
// real .git/info/exclude, and a link at any step of that path is refused, never followed; make still finishes.
// plant runs in the home's .git, with OUT a directory outside the repository, and makes a link there (or not).
// Returns whether the line went into the home's own exclude.
bool makeOverCheckout(const std::string& plant, std::string* outsideAfter, std::string* outsideBefore) {
    char tmpl[] = "one-home-excl-XXXXXX";
    const char* made = ::mkdtemp(tmpl);
    CHECK(made != nullptr);
    if (made == nullptr) return false;
    const std::string root = std::filesystem::absolute(made).string();
    const std::string home = std::filesystem::canonical(root).string();
    Paths p;
    p.home = home;
    p.dir = home + "/.nexus/server";
    std::filesystem::create_directories(p.dir);
    const std::string own = home + "/nexus/emma", outside = home + "/outside";
    std::filesystem::create_directories(outside + "/info");
    spit(outside + "/precious", "the person's own file\n");
    spit(outside + "/info/exclude", "outside exclude\n");
    CHECK(sh("git init -q '" + own + "' && cd '" + own + "/.git' && OUT='" + outside + "' && " + plant) == 0);
    *outsideBefore = "";
    for (const auto& [path, bytes] : tree(outside)) *outsideBefore += path + "=" + bytes + ";";
    ConfigRepo repo(p.dir + "/nexus-config");
    std::string why;
    CHECK(repo.open(&why));
    accounts::Registry r = emmaToday();
    r.ais[0].instances[0].dir = home + "/NexusWorkspaces/emma";
    std::filesystem::create_directories(home + "/NexusWorkspaces/emma");
    CHECK(repo.keep(r, "test: emma", &why));
    CHECK(homeCommand(p, {"make", "emma"}, "studio") == 0);
    *outsideAfter = "";
    for (const auto& [path, bytes] : tree(outside)) *outsideAfter += path + "=" + bytes + ";";
    struct stat st {};
    const std::string exclude = own + "/.git/info/exclude";
    const bool real = ::lstat(exclude.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
                      ::lstat((own + "/.git/info").c_str(), &st) == 0 && S_ISDIR(st.st_mode) &&
                      ::lstat((own + "/.git").c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    const bool added = real && slurp(exclude).find("\n/work/\n") != std::string::npos;
    std::filesystem::remove_all(root);
    return added;
}

void excludeNoFollow() {
    std::string after, before;
    // The normal case: the line goes into the checkout's own exclude.
    CHECK(makeOverCheckout("true", &after, &before));
    CHECK(after == before);
    // .git/info/exclude a link to a file outside: refused, the file untouched.
    CHECK(!makeOverCheckout("rm -f info/exclude && ln -s \"$OUT/precious\" info/exclude", &after, &before));
    CHECK(after == before);
    // A dangling link, which a create through it would make outside: refused, nothing made.
    CHECK(!makeOverCheckout("rm -f info/exclude && ln -s \"$OUT/made\" info/exclude", &after, &before));
    CHECK(after == before);
    // .git/info a link to a directory outside: refused, that directory's exclude untouched and nothing added there.
    CHECK(!makeOverCheckout("rm -rf info && ln -s \"$OUT/info\" info", &after, &before));
    CHECK(after == before);
    // .git itself a link to a directory outside: refused.
    CHECK(!makeOverCheckout("cd .. && mv .git \"$OUT/gitdir\" && ln -s \"$OUT/gitdir\" .git", &after, &before));
    CHECK(after == before);
    // .git/info/exclude a hard link to a file of the person's (0600, one the AI could not read): refused, not read,
    // so its bytes are never copied into an exclude file of the AI's; the file untouched.
    CHECK(!makeOverCheckout("chmod 600 \"$OUT/precious\" && rm -f info/exclude && ln \"$OUT/precious\" info/exclude",
                            &after, &before));
    CHECK(after == before);
    // The home itself a link to a checkout outside: refused, that checkout's exclude not written. (make still makes
    // the home's folders through the link, so only the exclude is looked at here.)
    CHECK(!makeOverCheckout("cd ../.. && mv emma \"$OUT/emmahome\" && ln -s \"$OUT/emmahome\" emma", &after, &before));
}

} // namespace

int main(int argc, char** argv) {
    const std::string group = argc > 1 ? argv[1] : "";
    if (group.empty() || group == "unit") {
        plainAI();
        noMemoryHome();
        plan();
        refusals();
        dropAndShow();
    }
    if (group.empty() || group == "functional") {
        make();
        excludeNoFollow();
    }
    if (failures != 0) {
        std::fprintf(stderr, "one_home_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("one_home_test: ok\n");
    return 0;
}
