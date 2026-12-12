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

std::string text(const std::vector<nexus::policy::RefusedDir>& refused) {
    std::string out;
    for (const auto& r : refused) out += (out.empty() ? "" : " | ") + r.text();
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
    const std::string& home, const std::vector<std::string>& writers, std::vector<nexus::policy::RefusedDir>* refused) {
    return nexus::policy::limitedWall(wall, argv, {}, false, home, writers, refused);
}

// The same, with its own directories (`ownDirs`) as the server names them: only those no other AI names.
nexus::policy::ProcessWall limitedWithOwnDirs(const nexus::policy::ProcessWall& wall, const std::vector<std::string>& argv,
    const std::string& home, const std::vector<std::string>& writers, const std::vector<std::string>& ownDirs,
    std::vector<nexus::policy::RefusedDir>* refused) {
    return nexus::policy::limitedWall(wall, argv, {}, false, home, writers, refused, {}, &ownDirs);
}

// The same, the driver's own line giving it `ownWrites` to write.
nexus::policy::ProcessWall limitedWithOwn(const nexus::policy::ProcessWall& wall, const std::vector<std::string>& argv,
    const std::string& home, const std::vector<std::string>& writers, const std::vector<std::string>& ownWrites,
    std::vector<nexus::policy::RefusedDir>* refused) {
    return nexus::policy::limitedWall(wall, argv, {}, false, home, writers, refused, ownWrites);
}
#endif

// An AI's configured directory that is a link, has one in its path, is on the floor, or is inside a directory another
// AI writes is never granted: every layer under the server resolves the name it is given, so the link's target (~/.ssh,
// ~/Documents, another AI's directory) would be what is granted. Real directories and real links.
void configuredDirs() {
#ifndef _WIN32
    namespace fs = std::filesystem;
    // In the temporary directory the environment names (TMPDIR), as a walled run has it.
    std::error_code tmpEc;
    std::string tmplText = (fs::temp_directory_path(tmpEc) / "nexus-wall-test-XXXXXX").string();
    if (tmpEc) tmplText = "/tmp/nexus-wall-test-XXXXXX";
    std::vector<char> tmplBuf(tmplText.begin(), tmplText.end());
    tmplBuf.push_back('\0');
    char* tmpl = tmplBuf.data();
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
            std::vector<nexus::policy::RefusedDir> refused;
            const auto got = limitedWith(wall, {"driver", "--cwd", emma, flag, d}, home, writers, &refused);
            const auto& list = write ? got.write : got.read;
            check(std::find(list.begin(), list.end(), d) == list.end() && refused.size() == 1,
                "a configured directory that is a link, on the floor or inside another AI's is refused",
                std::string(flag) + " " + d + " -> " + text(list) + " | " + text(refused));
        }
        std::vector<nexus::policy::RefusedDir> refused;
        // Another AI's directory: read, never written (a directory written is or holds no other AI's writer).
        const std::vector<std::string> argv = write ? std::vector<std::string>{"driver", "--cwd", emma, flag, shared}
            : std::vector<std::string>{"driver", "--cwd", emma, flag, shared, flag, other};
        const auto got = limitedWith(wall, argv, home, writers, &refused);
        const auto& list = write ? got.write : got.read;
        check(std::find(list.begin(), list.end(), shared) != list.end() &&
            (write || std::find(list.begin(), list.end(), other) != list.end()) && refused.empty(),
            "a configured directory that is its own real path, inside the wall, off the floor, is granted",
            std::string(flag) + " " + text(list) + " | " + text(refused));
    }
    // A directory written that is another AI's writer, or holds one (the work root holding emma's directory and the
    // other's), is refused: its writer could rename the one it holds and put a link in its place. Its own directory
    // it may hold, and read the others'.
    for (const std::string& d : {other, work}) {
        std::vector<nexus::policy::RefusedDir> refused;
        const auto got = limitedWith(wall, {"driver", "--cwd", emma + "/x", "--write-dir", d}, home, writers, &refused);
        check(std::find(got.write.begin(), got.write.end(), d) == got.write.end() && refused.size() == 1 &&
            refused[0].why.find("another AI writes") != std::string::npos,
            "a directory written that is or holds another AI's writer is refused", d + " | " + text(refused));
    }
    {
        std::vector<nexus::policy::RefusedDir> refused;
        const auto got = limitedWithOwnDirs(wall, {"driver", "--cwd", emma, "--write-dir", emma}, home, writers, {emma},
            &refused);
        check(refused.empty(), "a directory written may be the AI's own directory", text(refused));
        // Nothing is its own unless the server names it so: its --cwd alone is not.
        limitedWith(wall, {"driver", "--cwd", emma, "--write-dir", emma}, home, writers, &refused);
        check(refused.size() == 1 && refused[0].why.find("is " + emma) != std::string::npos,
            "by default nothing is the AI's own, its --cwd neither", text(refused));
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
                std::vector<nexus::policy::RefusedDir> refused;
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
        std::vector<nexus::policy::RefusedDir> refused;
        limitedWith(wall, {"driver", "--cwd", emma, "--read-dir", other + "/sub"}, home, {upperOther}, &refused);
        check(refused.size() == 1, "a directory inside a writer named in another case is refused", text(refused));
    }
#endif
    // The server starts the driver without each refused directory (Drivers: a driver grants its argv's directories).
    {
        std::vector<nexus::policy::RefusedDir> refused;
        const std::vector<std::string> argv = {"driver", "--cwd", emma, "--read-dir", work + "/to-ssh", "--read-dir",
            shared, "--write-dir", other + "/sub", "--limit", "cwd"};
        limitedWith(wall, argv, home, writers, &refused);
        check(nexus::policy::withoutRefusedDirs(argv, refused) == std::vector<std::string>{"driver", "--cwd", emma,
            "--read-dir", shared, "--limit", "cwd"}, "a refused directory is not passed to the driver",
            text(nexus::policy::withoutRefusedDirs(argv, refused)));
    }
    // Matched as whole pairs: a refused "/a b" never takes "/a" with it, nor a --write-dir the same as a refused --read-dir.
    {
        const std::vector<nexus::policy::RefusedDir> refused = {{"--read-dir", "/a b", "why"}, {"--read-dir", "/c", "why"}};
        const std::vector<std::string> argv = {"driver", "--read-dir", "/a", "--read-dir", "/a b", "--write-dir", "/c",
            "--read-dir", "/c"};
        check(nexus::policy::withoutRefusedDirs(argv, refused) == std::vector<std::string>{"driver", "--read-dir", "/a",
            "--write-dir", "/c"}, "a refused pair is matched whole", text(nexus::policy::withoutRefusedDirs(argv, refused)));
        check(nexus::policy::jsonStrings({"/a:b", "/q\"\\", "/n\n"}) == "[\"/a:b\",\"/q\\\"\\\\\",\"/n\\u000a\"]",
            "the writer list is a JSON array that loses no path", nexus::policy::jsonStrings({"/a:b", "/q\"\\", "/n\n"}));
    }
    // Nested directories written by two AIs: A's /x (a writer of A's, known to B's start), B's /x/b. Each is refused:
    // B's is inside A's, and A's holds B's.
    {
        fs::create_directories(shared + "/b");
        std::vector<nexus::policy::RefusedDir> refused;
        auto got = limitedWith(wall, {"driver", "--cwd", other, "--write-dir", shared + "/b"}, home, {emma, shared}, &refused);
        check(refused.size() == 1 && refused[0].why.find("inside " + shared) != std::string::npos,
            "B's directory written inside A's is refused", text(refused));
        refused.clear();
        got = limitedWith(wall, {"driver", "--cwd", emma, "--write-dir", shared}, home, {other, shared + "/b"}, &refused);
        check(refused.size() == 1 && refused[0].why.find("holds " + shared + "/b") != std::string::npos,
            "A's directory written that holds B's is refused", text(refused));
    }
    // The driver's own line gives it /D to write (every AI on that line writes /D): a directory inside /D (the
    // registry's /D/a) is refused, since another AI on the line could rename it; /D itself it may write. The same /D
    // named by another line is another's: written, refused. A writer named with a trailing slash is the same writer.
    {
        const std::string d = work + "/line-d";
        fs::create_directories(d + "/a");
        for (const char* flag : {"--read-dir", "--write-dir"}) {
            std::vector<nexus::policy::RefusedDir> refused;
            limitedWithOwn(wall, {"driver", "--cwd", emma, flag, d + "/a"}, home, {emma, other}, {d}, &refused);
            check(refused.size() == 1 && refused[0].why.find("inside " + d) != std::string::npos,
                "a directory inside the AI's own line's write directory is refused", std::string(flag) + " " + text(refused));
        }
        std::vector<nexus::policy::RefusedDir> refused;
        limitedWithOwn(wall, {"driver", "--cwd", emma, "--write-dir", d}, home, {emma, other}, {d}, &refused);
        check(refused.empty(), "the AI's own line's write directory is its own to write", text(refused));
        limitedWithOwn(wall, {"driver", "--cwd", emma, "--write-dir", d}, home, {emma, other, d}, {}, &refused);
        check(refused.size() == 1 && refused[0].why.find("is " + d) != std::string::npos,
            "another line's write directory is another's", text(refused));
        refused.clear();
        // Its own line's directory it may be, never hold: the other AIs on the line open it by name, and this AI,
        // writing its parent, could swap it under them.
        fs::create_directories(work + "/line-q/f");
        limitedWithOwn(wall, {"driver", "--cwd", emma, "--write-dir", work + "/line-q"}, home, {emma, other},
            {work + "/line-q/f"}, &refused);
        check(refused.size() == 1 && refused[0].why.find("holds " + work + "/line-q/f") != std::string::npos,
            "a directory written that holds the AI's own line's directory is refused", text(refused));
        refused.clear();
        limitedWith(wall, {"driver", "--cwd", emma, "--read-dir", d + "/a"}, home, {d + "/", d + "/./"}, &refused);
        check(refused.size() == 1, "a writer named with a trailing slash is the same writer", text(refused));
    }
    // Its own directory is its own (a directory it writes may hold it) only where no other AI names it: an instance
    // directory two AIs share is another's too, and a directory written that holds it is refused.
    {
        const std::string mine = work + "/own-m/me";
        fs::create_directories(mine);
        std::vector<nexus::policy::RefusedDir> refused;
        limitedWithOwnDirs(wall, {"driver", "--cwd", mine, "--write-dir", work + "/own-m"}, home, {mine, other},
            {mine}, &refused);
        check(refused.empty(), "a directory written may hold the AI's own directory, which no other AI names",
            text(refused));
        limitedWithOwnDirs(wall, {"driver", "--cwd", mine, "--write-dir", work + "/own-m"}, home, {mine, other}, {},
            &refused);
        check(refused.size() == 1 && refused[0].why.find("holds " + mine) != std::string::npos,
            "a directory written that holds the AI's directory another AI names too is refused", text(refused));
        check(nexus::policy::comparablePath(work + "/own-m/./me/") == nexus::policy::comparablePath(mine),
            "writers are compared normalized", nexus::policy::comparablePath(work + "/own-m/./me/"));
    }
    // The single-token form a driver's parser takes as well: --write-dir=/x is read, refused and dropped the same.
    {
        std::vector<nexus::policy::RefusedDir> refused;
        const std::vector<std::string> argv = {"driver", "--cwd", emma, "--write-dir=" + work + "/to-ssh",
            "--read-dir=" + work + "/to-docs", "--read-dir=" + shared};
        const auto got = limitedWith(wall, argv, home, writers, &refused);
        check(refused.size() == 2 && std::find(got.read.begin(), got.read.end(), shared) != got.read.end(),
            "a configured directory given as --flag=value is checked", text(refused));
        check(nexus::policy::withoutRefusedDirs(argv, refused) == std::vector<std::string>{"driver", "--cwd", emma,
            "--read-dir=" + shared}, "a refused --flag=value is not passed to the driver",
            text(nexus::policy::withoutRefusedDirs(argv, refused)));
    }
#if defined(__APPLE__)
    // A writer spelled in another Unicode normalization (NFD é) is the directory on disk (NFC é): compared as the file
    // system resolves it, the directory inside it is refused.
    {
        const std::string nfc = work + "/caf\xc3\xa9", nfd = work + "/cafe\xcc\x81";
        fs::create_directories(nfc + "/in");
        std::vector<nexus::policy::RefusedDir> refused;
        limitedWith(wall, {"driver", "--cwd", emma, "--read-dir", nfc + "/in"}, home, {nfd}, &refused);
        check(refused.size() == 1, "a writer spelled in NFD holds the NFC directory inside it", text(refused));
    }
#endif
    std::error_code ec;
    fs::remove_all(base, ec);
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
        "/private/var/db/timezone", "/dev", home + "/.nexus/server/builds/0123abcd"};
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
        context.temp, false, home, context.aiDirs);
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
    check(limitedWall(wall, {"driver", "--cwd", emma}, context.temp, false, home, context.aiDirs).deny.empty(),
        "a driver with no keep-out has nothing denied");
    // Every driver but one whose AI is configured admin, limited or not (owner, 2026-11-30: writes are "the AI's own
    // work dir plus tmp, for every AI"): its own directory and the temporary ones, never another AI's or the work root.
    // One configured admin (--no-sandbox, ais.json "admin"; any AI may be) keeps the server's whole wall.
    const std::vector<std::string> temps = {"/var/folders/ab/cd/T", "/private/var/folders/ab/cd/T",
        "/private/var/folders/ab/cd", "/tmp", "/private/tmp"};
    const std::vector<std::string> ais = {home + "/NexusWorkspaces/rowan", emma, "/Volumes/nova/ai/stella",
        "/Volumes/nova/ai/johnny", "/Volumes/nova/ai/aurora"};
    for (const std::string& self : ais) {
        const ProcessWall admin = limitedWall(wall, {"driver", "--cwd", self, "--no-sandbox"}, context.temp, true, home, context.aiDirs);
        check(admin.write == wall.write && admin.read == wall.read, "an AI configured admin keeps the whole wall", self);
        // A "--no-sandbox" word in the argv is no admin: only the server's mark (Command::admin) is. A non-admin
        // whose model is "--no-sandbox", or whose line gives one, stays walled.
        for (const std::vector<std::string>& words : {std::vector<std::string>{"driver", "--cwd", self, "--no-sandbox"},
                 {"driver", "--cwd", self, "--model", "--no-sandbox"}}) {
            const ProcessWall walled = limitedWall(wall, words, context.temp, false, home, context.aiDirs);
            check(walled.write != wall.write && !covers(walled.write, home + "/NexusWorkspaces/x"),
                "a --no-sandbox word without the server's mark leaves the wall in place", self);
            check(!workDirRefusal({"driver", "--cwd", home, "--model", "--no-sandbox"}, home, false).empty(),
                "a --no-sandbox word does not let a non-admin work in the home directory", self);
        }
        for (const std::vector<std::string>& extra : {std::vector<std::string>{}, {"--limit", "cwd"}}) {
            std::vector<std::string> argv = {"driver", "--cwd", self};
            argv.insert(argv.end(), extra.begin(), extra.end());
            const ProcessWall own = limitedWall(wall, argv, context.temp, false, home, context.aiDirs);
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
        const ProcessWall walled = limitedWall(wall, {"driver", "--cwd", self}, {own}, false, home, context.aiDirs);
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

    check(limitedWall(wall, {"driver", "--limit", "cwd", "--cwd", home + "/Music"}, context.temp, false, home, context.aiDirs).write ==
        std::vector<std::string>{"/var/folders/ab/cd/T", "/private/var/folders/ab/cd/T", "/private/var/folders/ab/cd",
        "/tmp", "/private/tmp"}, "a limited directory outside the wall is not made writable");

    // No AI but the admin writes the admin's directories (ais.json "admin" runs with no sandbox): one on another
    // volume, and one under the work root, which then becomes read only while each other AI's directory stays
    // writable as its own entry.
    const std::vector<std::string> admin = {"/Volumes/nova/ai/johnny", home + "/NexusWorkspaces/rowan"};
    const ProcessWall other = adminKeptOut(wall, {"driver", "--cwd", emma}, admin, context.temp, home, false);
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
        home, true).write == wall.write, "the admin's own driver keeps the whole wall");
    check(adminKeptOut(wall, {"driver", "--cwd", emma, "--model", "--no-sandbox"}, admin, context.temp, home, false).write ==
        other.write, "a --no-sandbox word without the server's mark keeps the admin's directories out");
    check(adminKeptOut(limited, {"driver", "--cwd", emma, "--limit", "cwd"}, admin, context.temp, home, false).write ==
        limited.write, "a limited driver's wall holds no admin directory to drop");
    check(adminKeptOut(wall, {"driver", "--cwd", emma}, {home, "/", "/tmp/admin"}, context.temp, home, false).write ==
        wall.write, "no admin directory is taken as the home directory or above it, and the temporary ones stay");

    // Every AI but the admin works in a directory of its own: one whose directory is the home directory, or a folder
    // that holds it, is not started, however the path is written; the admin is.
    for (const std::string& dir : {home, home + "/", std::string("/Users"), std::string("/"), home + "/x/..",
             home + "/./"}) {
        const std::string refused = workDirRefusal({"driver", "--cwd", dir}, home, false);
        check(refused.find("directory of its own") != std::string::npos, "an AI working in the home directory or above it is refused", dir);
        check(!workDirRefusal({"driver", "--cwd", dir, "--limit", "cwd"}, home, false).empty(), "limited or not", dir);
        check(workDirRefusal({"driver", "--cwd", dir, "--no-sandbox"}, home, true).empty(), "the admin is not refused", dir);
    }
    for (const std::string& dir : {emma, home + "/Music", std::string("/Users/uu"), std::string("/Volumes/nova/ai/johnny")})
        check(workDirRefusal({"driver", "--cwd", dir}, home, false).empty(), "an AI in a directory of its own starts", dir);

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

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
