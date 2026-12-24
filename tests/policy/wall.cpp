// The process wall (policy/rules/server/wall.star, policy/host.h processWall): the packaged server rules give
// exactly the AIs' work directories and the temporary directories to write, those and the system's read-only roots
// and this build to read, and nothing else in the home directory. No time, sockets, network or files.
#include "policy/host.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace {

int failures = 0;

void check(bool ok, const char* what, const std::string& got = {}) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s%s%s\n", what, got.empty() ? "" : ": ", got.c_str());
}

std::string text(const std::vector<std::string>& paths) {
    std::string out;
    for (const auto& p : paths) out += (out.empty() ? "" : " ") + p;
    return out;
}

bool covers(const std::vector<std::string>& roots, const std::string& path) {
    return std::any_of(roots.begin(), roots.end(), [&](const std::string& r) {
        return path == r || path.rfind(r + "/", 0) == 0;
    });
}


#ifndef _WIN32
// Builds a limited driver's wall with its configured directories (its --write-dir or --read-dir) against the real file
// system: the one place a link changes what a name grants.
nexus::policy::ProcessWall limitedWith(const nexus::policy::ProcessWall& wall, const std::vector<std::string>& argv,
    const std::string& home, const std::vector<std::string>& writers, std::vector<std::string>* refused) {
    return nexus::policy::limitedWall(wall, argv, {}, home, writers, refused);
}
#endif

// An AI's configured directory that is a link, has one in its path, is on the floor, or is inside a directory another
// AI writes is never granted: every layer under the server resolves the name it is given, so the link's target (~/.ssh,
// ~/Documents, another AI's directory) would be what is granted. Real directories and real links.
void configuredDirs() {
#ifndef _WIN32
    namespace fs = std::filesystem;
    char tmpl[] = "/tmp/nexus-wall-test-XXXXXX";
    if (mkdtemp(tmpl) == nullptr) {
        check(false, "a temporary directory for the configured-directory cases");
        return;
    }
    const std::string base = fs::canonical(tmpl).string();
    const std::string home = base + "/home", work = base + "/work";
    const std::string emma = work + "/emma", other = work + "/other", shared = work + "/shared";
    for (const std::string& d : {home + "/.ssh", home + "/Documents", home + "/.config/nova-bus", home + "/.config/gh",
             home + "/.nexus/server/harness", home + "/Library/Keychains", emma, other + "/sub", shared + "/sub"})
        fs::create_directories(d);
    fs::create_directory_symlink(home + "/.ssh", work + "/to-ssh");
    fs::create_directory_symlink(home + "/Documents", work + "/to-docs");
    fs::create_directory_symlink(other, work + "/to-other");
    fs::create_directory_symlink(shared, work + "/above");
    nexus::policy::ProcessWall wall;
    // The work root, and places a policy could name that the floor keeps out of an AI's configured directories.
    wall.write = {work, emma, other, home + "/.config", home + "/.nexus/server/harness", home + "/Library"};
    wall.read = {"/usr"};
    wall.read.insert(wall.read.end(), wall.write.begin(), wall.write.end());
    const std::vector<std::string> writers = {emma, other};
    for (const char* flag : {"--write-dir", "--read-dir"}) {
        const bool write = std::string(flag) == "--write-dir";
        for (const std::string& d : {work + "/to-ssh", work + "/to-docs", work + "/to-other", work + "/to-other/sub",
                 work + "/above/sub", home + "/.ssh", home + "/.config/nova-bus", home + "/.config/gh", home + "/.config",
                 home + "/.nexus/server/harness", home + "/Library/Keychains", home, other + "/sub", emma + "/x/..",
                 work + "/missing"}) {
            std::vector<std::string> refused;
            const auto got = limitedWith(wall, {"driver", "--cwd", emma, flag, d}, home, writers, &refused);
            const auto& list = write ? got.write : got.read;
            check(std::find(list.begin(), list.end(), d) == list.end() && refused.size() == 1,
                "a configured directory that is a link, on the floor or inside another AI's is refused",
                std::string(flag) + " " + d + " -> " + text(list) + " | " + text(refused));
        }
        std::vector<std::string> refused;
        const auto got = limitedWith(wall, {"driver", "--cwd", emma, flag, shared, flag, other}, home, writers,
            &refused);
        const auto& list = write ? got.write : got.read;
        check(std::find(list.begin(), list.end(), shared) != list.end() &&
            std::find(list.begin(), list.end(), other) != list.end() && refused.empty(),
            "a configured directory that is its own real path, inside the wall, off the floor, is granted",
            std::string(flag) + " " + text(list) + " | " + text(refused));
    }
    // The extra roots must change the result: real siblings under the work root that this AI cannot otherwise
    // reach, so a read under an existing system root cannot pass with --read-dir ignored.
    {
        const std::string cache = work + "/cache", docs = work + "/docs";
        fs::create_directories(cache);
        fs::create_directories(docs);
        std::vector<std::string> refused;
        const auto base = limitedWith(wall, {"driver", "--cwd", emma, "--limit", "cwd"}, home, writers, &refused);
        const auto extraDirs = limitedWith(wall, {"driver", "--cwd", emma, "--limit", "cwd", "--write-dir", cache,
            "--read-dir", docs}, home, writers, &refused);
        check(refused.empty(), "real extra directories are granted", text(refused));
        for (const auto& root : {cache, docs}) {
            const std::string file = root + "/nested/file";
            check(!covers(base.read, file) && !covers(base.write, file), "no access before the grant", file);
            check(covers(extraDirs.read, file), "both grants allow reading", file);
            check(covers(extraDirs.write, file) == (root == cache), "only the writable grant allows writing", file);
            const std::string sibling = root + "-other/file";
            check(!covers(extraDirs.read, sibling) && !covers(extraDirs.write, sibling), "no sibling access", sibling);
        }
    }
    // Every entry of the floor (kWallFloorStores, generated from policy/wall_floor.txt: policy/test_wall_floor.py holds
    // the copy to the list), named directly or a directory inside it, under a root that holds it; on macOS in another
    // case too (~/.SSH is ~/.ssh: canonical gives the case on disk, and the floor is compared in one case).
    for (const char* store : nexus::policy::kWallFloorStores) {
        const std::string place = home + "/" + store;
        fs::create_directories(place + "/in");
        nexus::policy::ProcessWall floorWall;
        floorWall.write = {fs::path(place).parent_path().string(), place};
        floorWall.read = floorWall.write;
        std::vector<std::string> names = {place, place + "/in"};
#if defined(__APPLE__)
        std::string upper = store;
        for (char& ch : upper) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        names.push_back(home + "/" + upper);
#endif
        for (const std::string& d : names)
            for (const char* flag : {"--write-dir", "--read-dir"}) {
                std::vector<std::string> refused;
                const auto got = limitedWith(floorWall, {"driver", "--cwd", emma, flag, d}, home, writers, &refused);
                const auto& list = std::string(flag) == "--write-dir" ? got.write : got.read;
                check(std::find(list.begin(), list.end(), d) == list.end() && refused.size() == 1,
                    "every floor entry is refused, named directly, inside it or in another case",
                    std::string(flag) + " " + d + " | " + text(refused));
            }
    }
#if defined(__APPLE__)
    // A writer named in another case is the same directory on macOS.
    {
        std::string upperOther = other;
        for (char& ch : upperOther) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        std::vector<std::string> refused;
        limitedWith(wall, {"driver", "--cwd", emma, "--read-dir", other + "/sub"}, home, {upperOther}, &refused);
        check(refused.size() == 1, "a directory inside a writer named in another case is refused", text(refused));
    }
#endif
    // The server starts the driver without each refused directory (Drivers: a driver grants its argv's directories).
    {
        std::vector<std::string> refused;
        const std::vector<std::string> argv = {"driver", "--cwd", emma, "--read-dir", work + "/to-ssh", "--read-dir",
            shared, "--write-dir", other + "/sub", "--limit", "cwd"};
        limitedWith(wall, argv, home, writers, &refused);
        check(nexus::policy::withoutRefusedDirs(argv, refused) == std::vector<std::string>{"driver", "--cwd", emma,
            "--read-dir", shared, "--limit", "cwd"}, "a refused directory is not passed to the driver",
            text(nexus::policy::withoutRefusedDirs(argv, refused)));
    }
    std::error_code ec;
    fs::remove_all(base, ec);
#endif
}

// NEXUS_AI_WRITERS is colon-joined, so a writer holding ':' (or not absolute) cannot be named in it: it is left out
// by name with why, never silently, and the rest are each named once.
void aiWriters() {
    std::vector<std::string> left;
    const std::string list = nexus::policy::aiWritersList(
        {"/w/emma", "", "/w/a:b", "/w/emma", "relative", "/tmp"}, &left);
    check(list == "/w/emma:/tmp", "the writers list names each plain absolute writer once", list);
    check(left.size() == 2, "a writer the list cannot name is told, each one", text(left));
    check(left.size() == 2 && left[0].rfind("/w/a:b is not a plain absolute path", 0) == 0 &&
            left[0].find(nexus::policy::kAIWritersVariable) != std::string::npos,
        "a writer holding ':' is told by name, with why", text(left));
    check(left.size() == 2 && left[1].rfind("relative is not a plain absolute path", 0) == 0,
        "a writer that is not absolute is told by name", text(left));
}

// Each directory the wall grants a walled AI to write (its own directory, its memory directory) is the directory itself
// at every start: a link at its name, a link in its path, something that is no directory, or a directory of another
// user refuses the start, naming the directory and the reason, and is never resolved and granted as what it names. A
// directory that was moved away with a link left at its name is refused like any other link. One that is not there is
// left to the layer that makes or refuses it; the admin (no wall) is not refused. Real directories and real links in a
// directory of the test's own.
void grantRoots() {
    using nexus::policy::grantRootRefusal;
    using nexus::policy::grantRootsRefusal;
    using nexus::policy::isOwnRealPath;
    // The comparison alone: no file is looked at.
    check(isOwnRealPath("/w/emma", "/w/emma", false) && isOwnRealPath("/w/emma", "/w/emma", true), "a path that resolves to itself");
    check(!isOwnRealPath("/w/emma", "/w/other", false) && !isOwnRealPath("/w/emma", "/w/other", true), "one that resolves elsewhere");
    for (const auto& [named, real] : std::vector<std::pair<std::string, std::string>>{
             {"/tmp/x", "/private/tmp/x"}, {"/var/folders/a/T/x", "/private/var/folders/a/T/x"}, {"/etc/x", "/private/etc/x"},
             {"/tmp", "/private/tmp"}, {"/Users/u/work", "/Users/u/Work"}}) {
        check(isOwnRealPath(named, real, true), "on macOS the system's links at the root and the case of a name are the same directory", named);
        check(!isOwnRealPath(named, real, false), "elsewhere they are another path", named);
    }
    check(!isOwnRealPath("/tmpx/a", "/private/tmpx/a", true) && !isOwnRealPath("/Users/u/tmp", "/private/Users/u/tmp", true) &&
          !isOwnRealPath("/tmp/x", "/private/tmp/y", true), "only the whole first component, and only to its own /private path");
#ifndef _WIN32
    namespace fs = std::filesystem;
    char tmpl[] = "/tmp/nexus-grant-root-test-XXXXXX";
    if (mkdtemp(tmpl) == nullptr) {
        check(false, "a temporary directory for the grant-root cases");
        return;
    }
    const std::string base = fs::canonical(tmpl).string();
    const unsigned me = ::getuid();
    const std::string work = base + "/work", emma = work + "/emma", elsewhere = base + "/elsewhere";
    const std::string memory = base + "/ais/emma/memory";
    for (const std::string& d : {emma, elsewhere + "/emma", memory, base + "/held"}) fs::create_directories(d);
    fs::create_directory_symlink(elsewhere, work + "/link");            // a link at the name
    fs::create_directory_symlink(elsewhere, base + "/above");           // a link in the path: above/emma
    fs::create_symlink(base + "/nowhere", work + "/dangling");          // a link to nothing
    { std::FILE* f = std::fopen((work + "/file").c_str(), "w"); if (f) std::fclose(f); }

    bool missing = true;
    check(grantRootRefusal(emma, me, &missing).empty() && !missing, "a directory that is its own real path is granted", grantRootRefusal(emma, me));
    check(grantRootRefusal(work + "/link", me) == "is a symbolic link (to " + elsewhere + ")", "a link at the name", grantRootRefusal(work + "/link", me));
    check(grantRootRefusal(work + "/dangling", me) == "is a symbolic link (to nothing that is there)", "a link to nothing", grantRootRefusal(work + "/dangling", me));
    check(grantRootRefusal(base + "/above/emma", me) == "is not its own real path (it is " + elsewhere + "/emma: a link stands in its path)",
        "a link in the path", grantRootRefusal(base + "/above/emma", me));
    check(grantRootRefusal(work + "/file", me) == "is not a directory", "a file", grantRootRefusal(work + "/file", me));
    check(grantRootRefusal(emma, me + 1) == "belongs to another user (uid " + std::to_string(me) + "), not the person nexus runs as",
        "a directory of another user", grantRootRefusal(emma, me + 1));
    check(grantRootRefusal(work + "/gone", me, &missing).empty() && missing, "one that is not there is not this layer's to refuse");
    check(grantRootRefusal(work + "/file/under", me, &missing).empty() && missing, "nor one under a file");
    check(grantRootRefusal("relative", me) == "is not a plain absolute path" && grantRootRefusal(emma + "/../emma", me) == "is not a plain absolute path",
        "a path that is not plain and absolute");

    // A link in the path whose name differs from its target only in case (a volume that tells case apart): on macOS the
    // compare alone would take it for the directory, so each component that differs is looked at.
    fs::create_directories(base + "/Case/own");
    check(!nexus::policy::caseLinkIn(base + "/Case/own", base + "/Case/own"), "the real path itself");
    if (!fs::exists(base + "/case")) {   // a volume that tells case apart; on one that ignores case no link can stand there
        fs::create_directory_symlink(base + "/Case", base + "/case");
        check(nexus::policy::caseLinkIn(base + "/case/own", base + "/Case/own"), "a component in another case that is a link");
        check(nexus::policy::caseLinkIn(base + "/CASE/own", base + "/Case/own"), "a spelling that is not there is no proof of the same entry");
        // A link in a component of the same case, leading into a directory spelled in another case (p/q to P/q).
        fs::create_directories(base + "/P/q/r");
        fs::create_directories(base + "/p");
        fs::create_directory_symlink(base + "/P/q", base + "/p/q");
        check(nexus::policy::caseLinkIn(base + "/p/q/r", base + "/P/q/r"), "a link in a component of the same case");
    } else {
        check(!nexus::policy::caseLinkIn(base + "/case/own", base + "/Case/own"), "on a volume that ignores case, the same entry");
    }

    // The start: --cwd and --memory-dir, each named in the refusal with what to do.
    auto start = [&](const std::string& cwd, const std::string& mem, bool admin = false) {
        std::vector<std::string> argv = {"driver", "--account", "a", "--cwd", cwd};
        if (!mem.empty()) argv.insert(argv.end(), {"--memory-dir", mem});
        if (admin) argv.push_back("--no-sandbox");
        return grantRootsRefusal(argv, me);
    };
    check(start(emma, memory).empty(), "an AI whose directories are themselves starts", start(emma, memory));
    check(start(emma, base + "/ais/emma/not-made-yet").empty(), "a memory directory not made yet is the driver's to make");
    check(start(work + "/link", memory) == "its directory, " + work + "/link, is a symbolic link (to " + elsewhere + "). The wall grants a "
        "directory only as itself, owned by the person nexus runs as, and never what a link names: put the directory itself at that "
        "name, or name the real directory as its \"dir\" in ais.json, and start it again", "the work directory's refusal, whole", start(work + "/link", memory));
    check(start(base + "/above/emma", memory).rfind("its directory, " + base + "/above/emma, is not its own real path", 0) == 0,
        "a work directory with a link in its path", start(base + "/above/emma", memory));
    check(start(work + "/file", "").rfind("its directory, " + work + "/file, is not a directory", 0) == 0, "a work directory that is a file");
    check(start(work + "/link", memory, true).empty() && start(emma, work + "/link", true).empty(), "the admin has no wall and is not refused");

    // The memory directory moved into another directory the AI writes, and a link to the person's files left at its name.
    fs::rename(memory, emma + "/moved");
    fs::create_directory_symlink(elsewhere, memory);
    const std::string swapped = start(emma, memory);
    check(swapped == "its memory directory, " + memory + ", is a symbolic link (to " + elsewhere + "). The wall grants a directory only as "
        "itself, owned by the person nexus runs as, and never what a link names: put the directory itself at that name, or name the "
        "real directory as its \"memory\" in ais.json, and start it again", "the memory directory's refusal, whole", swapped);
    // The same for the work directory: emptied, removed, and a link at its name.
    fs::rename(emma, base + "/held/emma");
    fs::create_directory_symlink(elsewhere, emma);
    check(start(emma, "").rfind("its directory, " + emma + ", is a symbolic link (to " + elsewhere + ")", 0) == 0,
        "a work directory replaced by a link", start(emma, ""));

    // limitedWall names the work directory by its name alone: the start's check is what keeps a link out of the wall.
    nexus::policy::ProcessWall wall;
    wall.write = {work};
    wall.read = {work};
    check(!grantRootsRefusal({"driver", "--cwd", emma}, me).empty() &&
          covers(nexus::policy::limitedWall(wall, {"driver", "--cwd", emma}, {}, base + "/home", {}).write, emma),
        "the wall would name the link, so the start is what refuses it");

    // A configured directory written is owned by the person nexus runs as (configuredDirRefusal, forWrite).
    fs::create_directories(work + "/shared");
    check(nexus::policy::configuredDirRefusal(work + "/shared", {work}, base + "/home", {}, true).empty(), "the person's own is granted to write",
        nexus::policy::configuredDirRefusal(work + "/shared", {work}, base + "/home", {}, true));
    fs::remove_all(base);
#endif
}

} // namespace

int main() {
    using namespace nexus::policy;
    const std::string home = "/Users/u";
    WallContext context;
    context.home = home;
    // An AI under the work root, one on another volume, and one with no directory of its own (the home directory).
    context.aiDirs = {home + "/NexusWorkspaces/emma", "/Volumes/nova/ai/johnny", home};
    context.temp = {"/var/folders/ab/cd/T", "/private/var/folders/ab/cd/T", "/private/var/folders/ab/cd", "/tmp",
        "/private/tmp"};
    context.install = {home + "/.nexus/server/builds/0123abcd"};
    context.harnessState = {home + "/.nexus/server/harness"};

    Host host("server");
    std::string why;
    // No applied bundle: the rules this build packages.
    const ProcessWall wall = processWall(host, "no-such-bundle.json", context, why);
    check(why.empty(), "the packaged rules answer process_wall", why);

    const std::vector<std::string> write = {home + "/NexusWorkspaces", home + "/NexusWorkspaces/emma",
        "/Volumes/nova/ai/johnny", "/var/folders/ab/cd/T", "/private/var/folders/ab/cd/T", "/private/var/folders/ab/cd",
        "/tmp", "/private/tmp"};
    check(wall.write == write, "write is the work root, each AI's directory and the temporary directories only",
        text(wall.write));

    // The system roots are an allow-list, the model's (MCSystemRoots in models/MCProcessWall.tla): never /System,
    // /Library or /Applications whole.
    std::vector<std::string> read = {"/usr", "/bin", "/sbin", "/opt/homebrew", "/opt/local", "/System/Library",
        "/System/Cryptexes", "/System/Volumes/Preboot/Cryptexes", "/System/iOSSupport", "/System/DriverKit",
        "/Library/Developer", "/Library/Frameworks", "/Library/Apple", "/Library/Java",
        "/Library/Preferences/com.apple.dt.Xcode.plist", "/private/etc", "/private/var/select",
        "/private/var/db/timezone", "/dev", "/private/var/run/com.apple.security.cryptexd/mnt",
        home + "/.nexus/server/builds/0123abcd"};
    read.insert(read.end(), write.begin(), write.end());
    check(wall.read == read, "read is the system roots, this build and what is written only", text(wall.read));
    check(wall.harness == std::vector<std::string>{home + "/.nexus/server/harness"},
        "harness is the harnesses' own state only", text(wall.harness));

    // Nothing else in the home directory, in either list.
    for (const char* place : {"", "/Music", "/Music/Music/Media.localized", "/Pictures", "/Movies", "/Documents",
             "/Desktop", "/Downloads", "/Library", "/Library/Messages", "/Library/Mail", "/.ssh", "/.nexus",
             "/.nexus/server/accounts", "/.nexus/server/harness", "/scratch/johnny-loop-agreement"}) {
        const std::string path = home + place;
        check(!covers(wall.read, path), "read leaves out", path);
        check(!covers(wall.write, path), "write leaves out", path);
    }
    check(!covers(wall.read, "/Volumes/nova"), "read leaves out the rest of the volume", "/Volumes/nova");
    check(!covers(wall.read, "/Users"), "read leaves out /Users", "/Users");
    // Nor the places a walk from / reached on 2026-11-30 before macOS put up its prompts: the data volume (every home
    // directory by firmlink), the machine's own /Library state, network volumes.
    for (const char* place : {"/", "/System", "/System/Volumes/Data", "/System/Volumes/Data/Users",
             "/System/Volumes/Data/home",
             "/Library", "/Library/Bluetooth", "/Library/Application Support/com.apple.TCC", "/Volumes", "/Applications"}) {
        check(!covers(wall.read, place), "read leaves out", place);
    }

    // A driver started limited to its directory gets its own directory and the temporary ones to write, never another
    // AI's directory or the work root above them; its configured directories as far as the wall grants them.
    const std::string emma = home + "/NexusWorkspaces/emma";
    // (Its configured directories here are not there, so none is granted: configuredDirs below has real ones.)
    const ProcessWall limited = limitedWall(wall, {"driver", "--account", "a", "--cwd", emma, "--limit", "cwd",
        "--keep-out", home + "/NexusWorkspaces/emma/k", "--write-dir", home + "/NexusWorkspaces/shared",
        "--write-dir", home + "/Music", "--read-dir", "/opt/homebrew/share", "--read-dir", home + "/Documents"},
        context.temp, home, context.aiDirs);
    check(limited.write == std::vector<std::string>{emma, "/var/folders/ab/cd/T",
        "/private/var/folders/ab/cd/T", "/private/var/folders/ab/cd", "/tmp", "/private/tmp"},
        "a limited driver writes its directory and the temporary ones, and no configured directory that is not there",
        text(limited.write));
    for (const std::string& other : std::vector<std::string>{"/Volumes/nova/ai/johnny", home + "/NexusWorkspaces"}) {
        check(!covers(limited.write, other), "a limited driver's write leaves out", other);
        check(!covers(limited.read, other), "a limited driver's read leaves out", other);
    }
    check(covers(limited.read, "/usr/lib") && covers(limited.read, "/opt/homebrew/share") &&
        covers(limited.read, emma + "/src") && !covers(limited.read, home + "/Documents"),
        "a limited driver reads the system roots, its read directories inside the wall and what it writes",
        text(limited.read));
    check(limited.harness == wall.harness, "the harness state is the harness's own, limited or not");
    check(limited.deny == std::vector<std::string>{home + "/NexusWorkspaces/emma/k"},
        "a limited driver's keep-outs are denied, even inside its own directory", text(limited.deny));
    check(limitedWall(wall, {"driver", "--cwd", emma}, context.temp, home, context.aiDirs).deny.empty(),
        "a driver with no keep-out has nothing denied");
    // Every driver but one whose AI is configured admin, limited or not (owner, 2026-11-30: writes are "the AI's own
    // work dir plus tmp, for every AI"): its own directory and the temporary ones, never another AI's or the work root.
    // One configured admin (--no-sandbox, ais.json "admin"; any AI may be) keeps the server's whole wall.
    const std::vector<std::string> temps = {"/var/folders/ab/cd/T", "/private/var/folders/ab/cd/T",
        "/private/var/folders/ab/cd", "/tmp", "/private/tmp"};
    const std::vector<std::string> ais = {home + "/NexusWorkspaces/rowan", emma, "/Volumes/nova/ai/stella",
        "/Volumes/nova/ai/johnny", "/Volumes/nova/ai/aurora"};
    for (const std::string& self : ais) {
        const ProcessWall admin = limitedWall(wall, {"driver", "--cwd", self, "--no-sandbox"}, context.temp, home, context.aiDirs);
        check(admin.write == wall.write && admin.read == wall.read, "an AI configured admin keeps the whole wall", self);
        for (const std::vector<std::string>& extra : {std::vector<std::string>{}, {"--limit", "cwd"}}) {
            std::vector<std::string> argv = {"driver", "--cwd", self};
            argv.insert(argv.end(), extra.begin(), extra.end());
            const ProcessWall own = limitedWall(wall, argv, context.temp, home, context.aiDirs);
            std::vector<std::string> want;
            if (covers(wall.write, self)) want.push_back(self);
            want.insert(want.end(), temps.begin(), temps.end());
            check(own.write == want, "a driver writes its own directory and the temporary ones only", self + " " + text(own.write));
            for (const std::string& other : ais) {
                if (other == self) continue;
                check(!covers(own.write, other) && !covers(own.write, other + "/x"), "a driver never writes another AI's directory",
                    self + " -> " + other);
                check(!covers(own.read, other), "a driver never reads another AI's directory", self + " -> " + other);
            }
            check(!covers(own.write, home + "/NexusWorkspaces/x") && !covers(own.write, home + "/rowan-working"),
                "a driver never writes the work root or the rest of the home directory", self);
        }
    }
    // Each AI but the admin gets a temporary directory of its own, never a shared one (owner's security sweep,
    // 2026-11-30: tmp in every wall is a per-AI tmp, never /tmp, /private/tmp or the whole TMPDIR parent; a stale
    // scratchpad there held the person's keys, readable by every AI). The server passes only that one as `temp`.
    const std::string tmpRoot = "/private/var/folders/ab/cd/T";
    std::vector<std::string> owns;
    for (const std::string& self : ais) {
        const std::string own = aiTemp(tmpRoot, self);
        check(own.rfind(tmpRoot + "/nexus-ai-", 0) == 0, "an AI's temporary directory is its own, inside TMPDIR", own);
        check(aiTemp(tmpRoot + "/", self) == own, "the same AI gets the same temporary directory", own);
        for (const std::string& seen : owns) check(seen != own, "two AIs never share a temporary directory", own);
        owns.push_back(own);
        const ProcessWall walled = limitedWall(wall, {"driver", "--cwd", self}, {own}, home, context.aiDirs);
        std::vector<std::string> want;
        if (covers(wall.write, self)) want.push_back(self);
        want.push_back(own);
        check(walled.write == want, "a driver writes its own directory and its own temporary one only",
            self + " " + text(walled.write));
        for (const std::string& shared : {std::string("/tmp"), std::string("/private/tmp"), tmpRoot,
                 std::string("/private/var/folders/ab/cd"), std::string("/var/folders/ab/cd/T"), std::string("/tmp/x"),
                 tmpRoot + "/x"}) {
            check(!covers(walled.write, shared), "a driver never writes a shared temporary directory", self + " " + shared);
            check(!covers(walled.read, shared), "a driver never reads a shared temporary directory", self + " " + shared);
        }
        for (const std::string& seen : owns)
            if (seen != own) check(!covers(walled.write, seen) && !covers(walled.read, seen),
                "a driver never reaches another AI's temporary directory", self + " -> " + seen);
    }
    check(aiTemp("relative", ais[0]).empty() && aiTemp(tmpRoot, "relative").empty() && aiTemp("", ais[0]).empty(),
        "no temporary directory from a path that is not absolute");

    check(limitedWall(wall, {"driver", "--limit", "cwd", "--cwd", home + "/Music"}, context.temp, home, context.aiDirs).write ==
        std::vector<std::string>{"/var/folders/ab/cd/T", "/private/var/folders/ab/cd/T", "/private/var/folders/ab/cd",
        "/tmp", "/private/tmp"}, "a limited directory outside the wall is not made writable");

    // No AI but the admin writes the admin's directories (ais.json "admin" runs with no sandbox): one on another
    // volume, and one under the work root, which then becomes read only while each other AI's directory stays
    // writable as its own entry.
    const std::vector<std::string> admin = {"/Volumes/nova/ai/johnny", home + "/NexusWorkspaces/rowan"};
    const ProcessWall other = adminKeptOut(wall, {"driver", "--cwd", emma}, admin, context.temp, home);
    check(other.write == std::vector<std::string>{emma, "/var/folders/ab/cd/T", "/private/var/folders/ab/cd/T",
        "/private/var/folders/ab/cd", "/tmp", "/private/tmp"},
        "another AI writes its own directory and the temporary ones, never the admin's or the root above it",
        text(other.write));
    for (const std::string& kept : {std::string("/Volumes/nova/ai/johnny"), home + "/NexusWorkspaces/rowan",
             home + "/NexusWorkspaces/rowan/CLAUDE.md", home + "/NexusWorkspaces"}) {
        check(!covers(other.write, kept), "another AI's write leaves out", kept);
        check(covers(other.read, kept), "another AI still reads", kept);
    }
    check(adminKeptOut(wall, {"driver", "--cwd", "/Volumes/nova/ai/johnny", "--no-sandbox"}, admin, context.temp,
        home).write == wall.write, "the admin's own driver keeps the whole wall");
    check(adminKeptOut(limited, {"driver", "--cwd", emma, "--limit", "cwd"}, admin, context.temp, home).write ==
        limited.write, "a limited driver's wall holds no admin directory to drop");
    check(adminKeptOut(wall, {"driver", "--cwd", emma}, {home, "/", "/tmp/admin"}, context.temp, home).write ==
        wall.write, "no admin directory is taken as the home directory or above it, and the temporary ones stay");

    // Every AI but the admin works in a directory of its own: one whose directory is the home directory, or a folder
    // that holds it, is not started, however the path is written; the admin is.
    for (const std::string& dir : {home, home + "/", std::string("/Users"), std::string("/"), home + "/x/..",
             home + "/./"}) {
        const std::string refused = workDirRefusal({"driver", "--cwd", dir}, home);
        check(refused.find("directory of its own") != std::string::npos, "an AI working in the home directory or above it is refused", dir);
        check(!workDirRefusal({"driver", "--cwd", dir, "--limit", "cwd"}, home).empty(), "limited or not", dir);
        check(workDirRefusal({"driver", "--cwd", dir, "--no-sandbox"}, home).empty(), "the admin is not refused", dir);
    }
    for (const std::string& dir : {emma, home + "/Music", std::string("/Users/uu"), std::string("/Volumes/nova/ai/johnny")})
        check(workDirRefusal({"driver", "--cwd", dir}, home).empty(), "an AI in a directory of its own starts", dir);

    // The floor, whatever a policy answers.
    std::vector<std::string> dropped;
    const auto kept = wallFloor({"/", "/Users", home, home + "/", home + "/.ssh", home + "/.ssh/keys", home + "/.nexus",
        home + "/.nexus/server", home + "/.nexus/server/accounts", home + "/.nexus/server/builds", "relative",
        "/a/../b", "/a/./b", "/a//b", "/a:b", home + "/Music", home + "/.nexus/server/builds/x",
        home + "/.nexus/server/harness/codex", "/tmp", "/tmp", home + "/.config", home + "/.config/nova-bus",
        home + "/.config/nova-bus/nexus-server", home + "/.config/nova-busy"}, home, &dropped);
    check(kept == std::vector<std::string>{home + "/Music", home + "/.nexus/server/builds/x",
        home + "/.nexus/server/harness/codex", "/tmp", home + "/.config/nova-busy"}, "the floor keeps only plain paths below home, never nova-bus's settings", text(kept));
    check(dropped.size() == 18, "the floor names each path it drops", text(dropped));
    // SEC-09: builds/<id> is read-only (disallowed when forWrite == true); Darwin case-folds protected home subdirs.
    std::vector<std::string> writeDropped;
    check(wallFloor({home + "/.nexus/server/builds/x", home + "/NexusWorkspaces/emma"}, home, &writeDropped, true) ==
              std::vector<std::string>{home + "/NexusWorkspaces/emma"} &&
              writeDropped == std::vector<std::string>{home + "/.nexus/server/builds/x"},
          "builds/<id> is refused when forWrite == true", text(writeDropped));
#if defined(__APPLE__)
    std::vector<std::string> caseDropped;
    check(wallFloor({home + "/.SSH", home + "/.NEXUS", home + "/.Config/Nova-Bus"}, home, &caseDropped).empty() &&
              caseDropped.size() == 3,
          "on Darwin case variants of ~/.ssh, ~/.nexus, and ~/.config/nova-bus are refused", text(caseDropped));
    check(wallFloor({home + "/.nexus/server/BUILDS"}, home).empty(),
          "on Darwin ~/.nexus/server/BUILDS itself is refused", "");
#endif
    check(wallFloor({"/tmp"}, "relative").empty(), "a home that is not absolute grants nothing");
    check(joinWall({"/a", "/b c"}) == "/a:/b c", "the lists are colon-joined", joinWall({"/a", "/b c"}));

    configuredDirs();
    aiWriters();
    grantRoots();

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
