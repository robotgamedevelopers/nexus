// The process wall (policy/rules/server/wall.star, policy/host.h processWall): the packaged server rules give
// exactly the AIs' work directories and the temporary directories to write, those and the system's read-only roots
// and this build to read, and nothing else in the home directory. No time, sockets, network or files.
#include "policy/host.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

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

    std::vector<std::string> read = {"/usr", "/bin", "/sbin", "/System", "/Library", "/Applications",
        "/opt/homebrew", "/opt/local", "/private/etc", home + "/.nexus/server/builds/0123abcd"};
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

    // The floor, whatever a policy answers.
    std::vector<std::string> dropped;
    const auto kept = wallFloor({"/", "/Users", home, home + "/", home + "/.ssh", home + "/.ssh/keys", home + "/.nexus",
        home + "/.nexus/server", home + "/.nexus/server/accounts", home + "/.nexus/server/builds", "relative",
        "/a/../b", "/a/./b", "/a//b", "/a:b", home + "/Music", home + "/.nexus/server/builds/x",
        home + "/.nexus/server/harness/codex", "/tmp", "/tmp"}, home, &dropped);
    check(kept == std::vector<std::string>{home + "/Music", home + "/.nexus/server/builds/x",
        home + "/.nexus/server/harness/codex", "/tmp"}, "the floor keeps only plain paths below home", text(kept));
    check(dropped.size() == 15, "the floor names each path it drops", text(dropped));
    check(wallFloor({"/tmp"}, "relative").empty(), "a home that is not absolute grants nothing");
    check(joinWall({"/a", "/b c"}) == "/a:/b c", "the lists are colon-joined", joinWall({"/a", "/b c"}));

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
