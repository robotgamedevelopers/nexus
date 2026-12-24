// Functional tests of a harness update's real ports (src/server/harness_update_posix.cpp) and steps
// (harness_update.h update, recover) on real files: fake harnesses that are small scripts written under this test's
// working directory, each answering --version and updating itself the way its kind of install does (a link flipped to a
// new versions/ file, as Claude Code's native install; a versions/ file deleted as it updates; one file replaced in
// place, as Antigravity's; a copy in nexus's own folder fetched beside by a fake fetcher, its file held by a hard
// link while the program's name is switched). The canary is a fake (the AI on the version 2.0.0 is not ready). Nothing
// outside ./harness_update_work is read or written, no vendor is asked, and no real harness or updater runs.

#include <sys/stat.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "server/harness_update.h"

namespace {

using namespace nexus;
using namespace nexus::server::harness;
namespace fs = std::filesystem;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

void writeScript(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << text;
    fs::permissions(p, fs::perms::owner_all);
}

// A version of a linked harness: `install <v>` writes versions/<v> (itself with another version) and flips bin/h to it;
// with `wipe`, it deletes its own file first, as an updater that keeps no version before.
std::string linkedVersion(const fs::path& root, const std::string& v, bool wipe) {
    const std::string r = root.string();
    return "#!/bin/sh\nV=" + v + "\n"
           "case \"$1\" in\n"
           "--version) echo \"$V (fake harness)\" ;;\n"
           "install)\n"
           "  sed \"s/^V=.*/V=$2/\" \"" + r + "/versions/$V\" > \"" + r + "/versions/$2.tmp\" || exit 3\n"
           "  chmod 700 \"" + r + "/versions/$2.tmp\" && mv -f \"" + r + "/versions/$2.tmp\" \"" + r + "/versions/$2\"\n" +
           (wipe ? "  rm -f \"" + r + "/versions/$V\"\n" : std::string()) +
           "  ln -s \"" + r + "/versions/$2\" \"" + r + "/bin/h.tmp\" && mv -f \"" + r + "/bin/h.tmp\" \"" + r + "/bin/h\"\n"
           "  ;;\n"
           "*) exit 2 ;;\n"
           "esac\n";
}

// A harness that is one file replaced in place by `update` with version `next`.
std::string plainVersion(const std::string& v, const std::string& next) {
    return "#!/bin/sh\nV=" + v + "\n"
           "case \"$1\" in\n"
           "--version) echo \"fake $V\" ;;\n"
           "update) sed \"s/^V=.*/V=" + next + "/\" \"$0\" > \"$0.tmp\" && chmod 700 \"$0.tmp\" && mv -f \"$0.tmp\" \"$0\" ;;\n"
           "*) exit 2 ;;\n"
           "esac\n";
}

// The fake canary: one AI, not ready on version 2.0.0, read from the program as the drivers would run it.
Ports withCanary(const std::string& program) {
    Ports p = posixPorts();
    p.canary = [program](const std::string&, std::vector<Ready>* ais, std::string* why) {
        Ports q = posixPorts();
        const std::string v = installedVersion(program, q, why);
        *ais = {Ready{"ai1", !v.empty() && v != "2.0.0", "its tools step failed on " + v}};
        return true;
    };
    return p;
}

Updater linkedUpdater() {
    return Updater{"claude", "h", {}, "", {"{program}", "install", "{version}"}, "", "by hand"};
}

fs::path fresh(const fs::path& work, const std::string& name) {
    const fs::path root = work / name;
    fs::remove_all(root);
    fs::create_directories(root / "bin");
    fs::create_directories(root / "versions");
    return root;
}

void testLinked(const fs::path& work) {
    const fs::path root = fresh(work, "linked");
    writeScript(root / "versions" / "1.0.0", linkedVersion(root, "1.0.0", false));
    fs::create_symlink(root / "versions" / "1.0.0", root / "bin" / "h");
    const std::string program = (root / "bin" / "h").string();
    const std::string keep = (root / "keep").string();
    Ports p = withCanary(program);
    std::string why;
    CHECK(installedVersion(program, p, &why) == "1.0.0");

    // A good version: kept, and the copy of the one before stays to go back to.
    Result r = update(linkedUpdater(), program, "1.5.0", keep, {}, p);
    CHECK(r.end == Result::End::Kept && r.from == "1.0.0" && r.to == "1.5.0");
    CHECK(installedVersion(program, p, &why) == "1.5.0");
    CHECK(fs::exists(fs::path(keep) / "1.0.0" / "1.0.0"));

    // A version on which the AI is not ready: the link goes back to 1.5.0.
    r = update(linkedUpdater(), program, "2.0.0", keep, {}, p);
    CHECK(r.end == Result::End::RolledBack && !r.backFailed);
    CHECK(contains(r.why, "ai1 was ready on 1.5.0 and is not on 2.0.0"));
    CHECK(installedVersion(program, p, &why) == "1.5.0");
    CHECK(fs::read_symlink(root / "bin" / "h") == root / "versions" / "1.5.0");
    CHECK(!fs::exists(root / "bin" / "h.nexus-relink"));

    // A stop in the middle of an update to 3.0.0: the link names 3.0.0; recover goes back to 1.5.0.
    CHECK(update(linkedUpdater(), program, "2.0.0", keep, {"2.0.0"}, p).end == Result::End::RolledBack);
    Ports run = posixPorts();
    Command c{program, {"install", "3.0.0"}, program + " install 3.0.0"};
    CHECK(run.run(c, 30).end == CommandResult::End::Exited);
    CHECK(installedVersion(program, p, &why) == "3.0.0");
    r = recover(linkedUpdater(), program, "1.5.0", keep, p);
    CHECK(r.end == Result::End::RolledBack && !r.backFailed);
    CHECK(installedVersion(program, p, &why) == "1.5.0");
}

void testWiped(const fs::path& work) {
    const fs::path root = fresh(work, "wiped");
    writeScript(root / "versions" / "1.0.0", linkedVersion(root, "1.0.0", true));
    fs::create_symlink(root / "versions" / "1.0.0", root / "bin" / "h");
    const std::string program = (root / "bin" / "h").string();
    Ports p = withCanary(program);
    // The updater deletes 1.0.0 as it installs 2.0.0; going back puts the kept copy where it was.
    const Result r = update(linkedUpdater(), program, "2.0.0", (root / "keep").string(), {}, p);
    CHECK(r.end == Result::End::RolledBack && !r.backFailed);
    std::string why;
    CHECK(installedVersion(program, p, &why) == "1.0.0");
    CHECK(fs::exists(root / "versions" / "1.0.0"));
}

void testPlain(const fs::path& work) {
    const fs::path root = fresh(work, "plain");
    const fs::path file = root / "bin" / "agy";
    const std::string program = file.string();
    const std::string keep = (root / "keep").string();
    const Updater u{"antigravity", "agy", {}, "", {"{program}", "update"}, "", "by hand"};
    std::string why;
    // 1.4.0 updates itself in place to 2.0.0, on which the AI is not ready: the kept copy goes back over it.
    writeScript(file, plainVersion("1.4.0", "2.0.0"));
    Ports p = withCanary(program);
    Result r = update(u, program, "", keep, {}, p);
    CHECK(r.end == Result::End::RolledBack && !r.backFailed);
    CHECK(installedVersion(program, p, &why) == "1.4.0");
    CHECK((fs::status(file).permissions() & fs::perms::owner_exec) != fs::perms::none);
    // Then to 1.5.0: kept.
    writeScript(file, plainVersion("1.4.0", "1.5.0"));
    r = update(u, program, "", keep, {}, p);
    CHECK(r.end == Result::End::Kept && r.to == "1.5.0");
    CHECK(installedVersion(program, p, &why) == "1.5.0");
}

// nexus's own copy whose drivers name its file (no link): the server holds starts on a hard link to that file
// (holdFile); the fetcher places the new version beside it and prints its path, and the program's name becomes a link
// to it. The held file, which a turn running it keeps too, still runs the version before (TurnBinaryUnchanged); the
// next update switches the link; a version refused puts the copy kept back over the name.
void testOwnCopy(const fs::path& work) {
    const fs::path root = fresh(work, "own");
    const fs::path hb = root / "harness-binaries";
    const fs::path template_ = root / "template";
    writeScript(template_, plainVersion("0.0.0", "0.0.0"));
    const fs::path fetcher = root / "fetch";
    writeScript(fetcher, "#!/bin/sh\nd=\"" + hb.string() + "/codex-$1-test\"\nmkdir -p \"$d\" && "
                         "sed \"s/^V=.*/V=$1/\" \"" + template_.string() + "\" > \"$d/codex\" && chmod 700 \"$d/codex\" && "
                         "echo \"$d/codex\"\n");
    Updater own{"codex", "codex", {}, "", {fetcher.string(), "{version}"}, "", "by hand"};
    own.places = true;
    own.beside = true;
    const std::string keep = (root / "keep").string();
    std::string why;
    const fs::path before = hb / "codex-1.0.0" / "codex";
    writeScript(before, plainVersion("1.0.0", "1.0.0"));
    const std::string program = before.string();
    Ports p = withCanary(program);
    CHECK(besideInstall(own, p.chain(program)));
    const std::string hold = holdFile(program, &why);
    CHECK(!hold.empty() && fs::equivalent(hold, before));
    Result r = update(own, program, "1.5.0", keep, {}, p);
    CHECK(r.end == Result::End::Kept && r.from == "1.0.0" && r.to == "1.5.0");
    CHECK(fs::is_symlink(before) && fs::read_symlink(before) == hb / "codex-1.5.0-test" / "codex");
    CHECK(installedVersion(program, p, &why) == "1.5.0");
    CHECK(installedVersion(hold, p, &why) == "1.0.0");   // what starts ran during the update: the version before
    releaseHold(hold);
    CHECK(!fs::exists(hold) && !fs::exists(hb / "codex-1.0.0" / ".nexus-held-codex"));
    // Now a link: a version on which the AI is not ready, and the link goes back to 1.5.0's file.
    r = update(own, program, "2.0.0", keep, {}, p);
    CHECK(r.end == Result::End::RolledBack && !r.backFailed);
    CHECK(fs::read_symlink(before) == hb / "codex-1.5.0-test" / "codex");
    CHECK(installedVersion(program, p, &why) == "1.5.0");
    // A file refused on its first update: the copy kept goes back over the name, a file again.
    const fs::path other = hb / "codex-1.0.1" / "codex";
    writeScript(other, plainVersion("1.0.1", "1.0.1"));
    Ports q = withCanary(other.string());
    r = update(own, other.string(), "2.0.0", (root / "keep-other").string(), {}, q);
    CHECK(r.end == Result::End::RolledBack && !r.backFailed);
    CHECK(!fs::is_symlink(other) && installedVersion(other.string(), q, &why) == "1.0.1");
    // No file to hold: said, nothing made.
    CHECK(holdFile((root / "none").string(), &why).empty() && contains(why, "cannot hold"));
}

} // namespace

int main() {
    const fs::path work = fs::current_path() / "harness_update_work";
    fs::remove_all(work);
    testLinked(work);
    testWiped(work);
    testPlain(work);
    testOwnCopy(work);
    if (failures == 0) fs::remove_all(work);
    else std::fprintf(stderr, "harness_update_functional: %d failures (files kept in %s)\n", failures,
                      work.string().c_str());
    return failures == 0 ? 0 : 1;
}
