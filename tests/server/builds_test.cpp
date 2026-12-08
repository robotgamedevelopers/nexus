// Unit tests of placement's text and decisions (src/server/build_manifest.h, src/server/sha256.h): the hash, the
// manifest and its reading, the evidence, the formats rule, the names in the builds directory, prune's choice and the
// build a program path is in, and what the store and config on disk require (readDiskFormats, over MemFs). Logic only:
// no files, no clock, no sockets. The filesystem verbs are builds_functional's; the steps' order is the model's
// (models/placement) and its trace walk's.
//
// Usage: builds_test <group>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "server/build_manifest.h"
#include "server/builds.h"
#include "server/sha256.h"
#include "store/fs.h"
#include "store/store.h"

namespace {

using namespace nexus::server;
using namespace nexus::server::builds;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

const std::string kH1(64, 'a');
const std::string kH2(64, 'b');
const std::string kH3(64, 'c');

Entry file(const std::string& path, const std::string& bytes, bool exec = false) {
    Entry e;
    e.kind = EntryKind::File;
    e.path = path;
    e.exec = exec;
    e.size = bytes.size();
    e.sha = sha256Hex(bytes);
    return e;
}
Entry dirEntry(const std::string& path) {
    Entry e;
    e.kind = EntryKind::Dir;
    e.path = path;
    return e;
}
Entry link(const std::string& path, const std::string& target) {
    Entry e;
    e.kind = EntryKind::Link;
    e.path = path;
    e.target = target;
    return e;
}

std::vector<Entry> tree(const std::string& program, const std::string& driver) {
    return {dirEntry("bin"), file("bin/nexus-server", program, true), dirEntry("drivers"),
            dirEntry("drivers/claude"), file("drivers/claude/main.js", driver), link("drivers/main.js", "claude/main.js"),
            file("formats", "format store-record 3 3\n")};
}

// FIPS 180-4's examples, and a message across a block's edge.
void sha() {
    CHECK(sha256Hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    Sha256 split;
    const std::string million(1000000, 'a');
    split.update(million.data(), 333333);
    split.update(million.data() + 333333, million.size() - 333333);
    CHECK(split.hex() == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

void manifest() {
    const std::vector<Entry> a = tree("program 1", "driver 1");
    // The hash is of every entry, in path order whatever order they were found in.
    std::vector<Entry> shuffled(a.rbegin(), a.rend());
    CHECK(treeHash(a) == treeHash(shuffled));
    CHECK(isHash(treeHash(a)));
    // The driver tree is in the hash: a driver changed is another build.
    CHECK(treeHash(a) != treeHash(tree("program 1", "driver 2")));
    CHECK(treeHash(a) != treeHash(tree("program 2", "driver 1")));
    // The reversed fault's hash leaves it out (and so cannot tell those two apart).
    CHECK(treeHash(a, true) == treeHash(tree("program 1", "driver 2"), true));
    // A mode is in it, and a link's target.
    std::vector<Entry> b = a;
    b[1].exec = false;
    CHECK(treeHash(a) != treeHash(b));
    b = a;
    b[5].target = "claude/other.js";
    CHECK(treeHash(a) != treeHash(b));

    Manifest m;
    m.entries = a;
    m.tree = treeHash(a);
    std::string why;
    CHECK(readFormats("format store-record 3 3\n", &m.formats, &why));
    m.tested = true;
    m.run = "ctest 120 passed";
    const std::string text = manifestText(m);
    Manifest back;
    CHECK(readManifest(text, &back, &why));
    CHECK(back.tree == m.tree && back.tested && back.run == m.run && back.formats == m.formats);
    CHECK(back.entries.size() == a.size());
    // Incomplete: no end, or cut anywhere before it.
    const std::string noEnd = text.substr(0, text.rfind("end\n"));
    CHECK(!readManifest(noEnd, &back, &why) && has(why, "incomplete"));
    for (std::size_t cut = 0; cut < text.size() - 1; cut += 7) {
        CHECK(!readManifest(text.substr(0, cut), &back, &why));
    }
    // Its tree must be the hash of what it lists: an entry changed, added or removed is refused.
    std::string tampered = text;
    const std::size_t at = tampered.find(sha256Hex("driver 1"));
    tampered.replace(at, 64, sha256Hex("driver 2"));
    CHECK(!readManifest(tampered, &back, &why) && has(why, "not the hash"));
    // A tested line for another tree (a stale mark), before `tree`, or followed by a second `tree` is refused.
    std::string stale = text;
    const std::size_t tl = stale.find("tested ");
    stale.replace(tl + 7, 64, kH1);
    CHECK(!readManifest(stale, &back, &why) && has(why, "tested"));
    std::string beforeTree = "nexus-build 1\ntested  pass early\n" + text.substr(std::strlen("nexus-build 1\n"));
    CHECK(!readManifest(beforeTree, &back, &why));
    std::string twoTrees = "nexus-build 1\ntree " + kH1 + "\ntested " + kH1 + " pass other\ntree " + m.tree + "\n" +
                           formatsText(m.formats) + entriesText(m.entries) + "end\n";
    CHECK(!readManifest(twoTrees, &back, &why) && has(why, "twice"));
    // A line it does not know, and one after end.
    CHECK(!readManifest(text + "more\n", &back, &why) && has(why, "after `end`"));
    CHECK(!readManifest("nexus-build 2\n", &back, &why));
    // Untested: no tested line, and the manifest says so.
    m.tested = false;
    CHECK(readManifest(manifestText(m), &back, &why) && !back.tested);

    // Paths: inside the build, under its top-level names, nothing odd.
    CHECK(pathProblem("bin/nexus-server").empty());
    CHECK(pathProblem("nexus.app/Contents/MacOS/nexus").empty());   // a build from before the one program
    CHECK(pathProblem("Nexus.app/Contents/MacOS/Nexus").empty());
    CHECK(pathProblem("bin/nexus").empty());
    CHECK(!pathProblem("").empty());
    CHECK(!pathProblem("/bin/x").empty());
    CHECK(!pathProblem("bin/../x").empty());
    CHECK(!pathProblem("bin/./x").empty());
    CHECK(!pathProblem("bin//x").empty());
    CHECK(!pathProblem("etc/passwd").empty());
    CHECK(!pathProblem("manifest").empty());
    CHECK(!pathProblem(std::string("bin/a\tb")).empty());
    CHECK(!pathProblem(std::string("bin/a\nb")).empty());
    CHECK(!pathProblem("bin/" + std::string(1100, 'x')).empty());
    // Links stay inside the build.
    CHECK(linkProblem("drivers/main.js", "claude/main.js").empty());
    CHECK(linkProblem("drivers/claude/x", "../main.js").empty());
    CHECK(!linkProblem("drivers/main.js", "/etc/passwd").empty());
    CHECK(!linkProblem("drivers/main.js", "../../outside").empty());
    CHECK(!linkProblem("bin/x", "../../../etc").empty());
}

void evidence() {
    Evidence e{kH1, "pass", "ctest: 120 tests, 0 failed"};
    Evidence back;
    std::string why;
    CHECK(readEvidence(evidenceText(e), &back, &why));
    CHECK(back.tree == kH1 && back.result == "pass" && back.run == e.run);
    CHECK(!readEvidence("", &back, &why));
    CHECK(!readEvidence("nexus-test-evidence 1\nresult pass\n", &back, &why) && has(why, "tree"));
    CHECK(!readEvidence("nexus-test-evidence 1\ntree " + kH1 + "\n", &back, &why) && has(why, "result"));
    CHECK(!readEvidence("nexus-test-evidence 1\ntree abc\nresult pass\n", &back, &why));
    CHECK(!readEvidence("nexus-test-evidence 2\ntree " + kH1 + "\nresult pass\n", &back, &why));
    CHECK(!readEvidence("nexus-test-evidence 1\ntree " + kH1 + "\nresult pass\nwhat x\n", &back, &why));
    // A failing result reads (place refuses it, saying what it said).
    CHECK(readEvidence("nexus-test-evidence 1\ntree " + kH1 + "\nresult fail\n", &back, &why) &&
          back.result == "fail");
}

void formats() {
    Formats f;
    std::string why;
    CHECK(readFormats("# a comment\n\nformat store-record 3 3\nformat config 2 2\n", &f, &why));
    CHECK(f.size() == 2 && findFormat(f, "config") != nullptr && findFormat(f, "config")->writes == 2);
    CHECK(readFormats(formatsText(f), &f, &why) && f.size() == 2);
    CHECK(!readFormats("format store-record 3\n", &f, &why));
    CHECK(!readFormats("format store-record 3 4\n", &f, &why));      // a reader past what it writes
    CHECK(!readFormats("format a 1 1\nformat a 2 1\n", &f, &why));   // twice
    CHECK(!readFormats("version 3\n", &f, &why));
    // This build's own file reads, and names the checked formats.
    CHECK(readFormats(thisBuildFormats(), &f, &why));
    for (const std::string& n : kCheckedFormats) {
        CHECK(findFormat(f, n) != nullptr);
    }
    CHECK(findFormat(f, "link") != nullptr && findFormat(f, "driver-protocol") != nullptr);

    // The rule: the target must read what the current build writes, per checked format.
    Formats cur;
    Formats tgt;
    CHECK(readFormats("format store-record 4 4\nformat config 2 2\nformat link 9 9\n", &cur, &why));
    CHECK(readFormats("format store-record 4 3\nformat config 2 2\nformat link 1 1\n", &tgt, &why));
    CHECK(formatsRefusal(tgt, kH2, cur, kH1).empty());              // the link is negotiated, not checked
    CHECK(readFormats("format store-record 3 3\nformat config 2 2\n", &tgt, &why));
    std::string r = formatsRefusal(tgt, kH2, cur, kH1);
    CHECK(has(r, "store-record") && has(r, "at least 4") && has(r, kH2));
    // A newer target, reading the current's older writes, is fine.
    CHECK(formatsRefusal(cur, kH1, tgt, kH2).empty());
    // A target that states none of a format the current writes is refused.
    CHECK(readFormats("format store-record 4 4\n", &tgt, &why));
    CHECK(has(formatsRefusal(tgt, kH2, cur, kH1), "states no config"));
    // A current that states nothing has nothing to check.
    CHECK(formatsRefusal(tgt, kH2, Formats{}, kH1).empty());
}

void names() {
    CHECK(classify(kH1) == NameKind::Build);
    CHECK(classify("active") == NameKind::Active);
    CHECK(classify(".tmp-12-1") == NameKind::Tmp);
    CHECK(classify(".pair-12-1") == NameKind::PairTmp);
    CHECK(classify(".active-12-1") == NameKind::ActiveTmp);
    CHECK(classify(".gone-12-1") == NameKind::Gone);
    CHECK(classify(pairName(kH1, kH2)) == NameKind::Pair);
    CHECK(classify(pairName(kH1, "")) == NameKind::Pair);
    CHECK(classify("pair-" + kH1) == NameKind::Other);
    CHECK(classify("pair-" + kH1 + "-xyz") == NameKind::Other);
    CHECK(classify(std::string(64, 'A')) == NameKind::Other);   // a hash is lowercase
    CHECK(classify("notes.txt") == NameKind::Other);
    std::string c;
    std::string p;
    CHECK(readPairName(pairName(kH1, kH2), &c, &p) && c == kH1 && p == kH2);
    CHECK(readPairName(pairName(kH1, ""), &c, &p) && c == kH1 && p.empty());
    CHECK(pairName(kH1, "") == "pair-" + kH1 + "-none");
    CHECK(!readPairName("pair-" + kH1 + "-" + kH2 + "x", &c, &p));
}

void prune() {
    const std::vector<Placed> all{{kH1, 10}, {kH2, 20}, {kH3, 30}, {std::string(64, 'd'), 40},
                                  {std::string(64, 'e'), 50}};
    // Current and previous never; then the newest `keep` of the rest kept; the rest oldest first.
    std::vector<std::string> out = pruneCandidates(all, std::string(64, 'e'), kH1, 1);
    CHECK((out == std::vector<std::string>{kH2, kH3}));
    out = pruneCandidates(all, std::string(64, 'e'), kH1, 0);
    CHECK((out == std::vector<std::string>{kH2, kH3, std::string(64, 'd')}));
    out = pruneCandidates(all, std::string(64, 'e'), kH1, 9);
    CHECK(out.empty());
    out = pruneCandidates(all, kH3, "", 0);
    CHECK(out.size() == 4 && out.front() == kH1);
    // Ties on time go by hash, whatever order the directory gave.
    const std::vector<Placed> tie{{kH2, 5}, {kH1, 5}, {kH3, 1}};
    const std::vector<Placed> tie2{{kH1, 5}, {kH3, 1}, {kH2, 5}};
    CHECK(pruneCandidates(tie, "", "", 1) == pruneCandidates(tie2, "", "", 1));
}

void program() {
    CHECK(buildOfProgram("/home/me/.nexus/server/builds/" + kH1 + "/bin/nexus-server") == kH1);
    CHECK(buildOfProgram("/home/me/build/bin/nexus-server").empty());
    // The one program (launch_mode.h) at its place in a build: bin/nexus, or the macOS application's executable.
    CHECK(buildOfProgram("/home/me/.nexus/server/builds/" + kH1 + "/bin/nexus") == kH1);
    CHECK(buildOfProgram("/Users/me/.nexus/server/builds/" + kH1 + "/Nexus.app/Contents/MacOS/Nexus") == kH1);
    CHECK(buildOfProgram("/Users/me/.nexus/server/builds/" + kH1 + "/nexus.app/Contents/MacOS/nexus").empty());
    CHECK(buildOfProgram("/Users/me/.nexus/server/builds/" + kH1 + "/Nexus.app/Contents/MacOS/Other").empty());
    CHECK(buildOfProgram("/Users/me/Applications/Nexus.app/Contents/MacOS/Nexus").empty());
    CHECK(folderOfProgram("/b/builds/" + kH1 + "/Nexus.app/Contents/MacOS/Nexus") == "/b/builds/" + kH1);
    CHECK(folderOfProgram("/b/builds/" + kH1 + "/bin/nexus") == "/b/builds/" + kH1);
    CHECK(folderOfProgram("/b/builds/" + kH1 + "/bin/nexus-server") == "/b/builds/" + kH1);
    CHECK(folderOfProgram("/opt/build/nexus").empty() && folderOfProgram("bin/nexus").empty());
    CHECK(folderOfProgram("/x/bin/nexus-serverx").empty());

    // What a build starts by, bin/nexus-server: the program itself (a build from before the one program), or a link
    // inside the build to the one program; anything else is refused at place.
    const std::string sh = "#!/bin/sh\n";
    CHECK(programProblem({dirEntry("bin"), file("bin/nexus-server", sh, true)}).empty());
    CHECK(programProblem({dirEntry("bin"), file("bin/nexus", sh, true), link("bin/nexus-server", "nexus")}).empty());
    CHECK(programProblem({dirEntry("Nexus.app"), dirEntry("Nexus.app/Contents"), dirEntry("Nexus.app/Contents/MacOS"),
                          file("Nexus.app/Contents/MacOS/Nexus", sh, true), dirEntry("bin"),
                          link("bin/nexus", "../Nexus.app/Contents/MacOS/Nexus"), link("bin/nexus-server", "nexus")})
              .empty());
    CHECK(has(programProblem({dirEntry("bin")}), "no bin/nexus-server"));
    CHECK(has(programProblem({dirEntry("bin"), file("bin/nexus-server", sh, false)}), "not executable"));
    CHECK(has(programProblem({dirEntry("bin"), link("bin/nexus-server", "nexus")}), "does not hold"));
    CHECK(has(programProblem({dirEntry("bin"), file("bin/nexus", sh, false), link("bin/nexus-server", "nexus")}),
              "bin/nexus is not executable"));
    CHECK(has(programProblem({dirEntry("bin"), link("bin/nexus-server", "../../x")}), "outside the build"));
    CHECK(has(programProblem({dirEntry("bin"), link("bin/nexus-server", ".")}), "a directory"));
    CHECK(has(programProblem({dirEntry("bin"), link("bin/a", "nexus-server"), link("bin/nexus-server", "a")}),
              "more than 8 links"));
    CHECK(buildOfProgram("/home/me/.nexus/server/builds/.tmp-1-2/bin/nexus-server").empty());
    CHECK(buildOfProgram("/home/me/.nexus/server/other/" + kH1 + "/bin/nexus-server").empty());
    CHECK(buildOfProgram("nexus-server").empty());
    // Help: every verb has its own, each stating its exit statuses.
    for (const char* v : {"place", "hash", "formats", "list", "verify", "current", "back", "prune", "remove"}) {
        CHECK(!help(v).empty() && has(help(v), "Exit"));
    }
    CHECK(help("nonsense").empty());
    CHECK(has(help(""), "place") && has(help(""), "prune"));
}

// The server runs only its own build's verified Claude helper (an older one renews a login itself): one with other
// bytes is refused, never run; a missing one is left to the callers to name. Files in the test's working directory.
void helper() {
    const std::string dir = "builds_test_helper";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directory(dir);
    const std::string ours = "#!/usr/bin/python3 -I\n# this build\n";
    std::string why;
    CHECK(helperOfBuild(dir, sha256Hex(ours), &why) == dir + "/nexus-claude-auth");
    std::ofstream(dir + "/nexus-claude-auth", std::ios::binary) << ours;
    CHECK(helperOfBuild(dir, sha256Hex(ours), &why) == dir + "/nexus-claude-auth" && why.empty());
    std::ofstream(dir + "/nexus-claude-auth", std::ios::binary) << "#!/usr/bin/python3 -I\n# an older build\n";
    CHECK(helperOfBuild(dir, sha256Hex(ours), &why).empty());
    CHECK(has(why, "is not the helper this program was built with (sha256 " + sha256Hex(ours) + ")"));
    // The refusal names whose digest the helper was held to, as the caller says it.
    CHECK(helperOfBuild(dir, sha256Hex(ours), &why, "build abc's manifest lists").empty() &&
          has(why, "is not the helper build abc's manifest lists (sha256 " + sha256Hex(ours) + ")"));
    // One that cannot be read is refused too: the check never fails open.
    std::ofstream(dir + "/nexus-claude-auth", std::ios::binary | std::ios::trunc) << ours;
    std::filesystem::permissions(dir + "/nexus-claude-auth", std::filesystem::perms::none);
    why.clear();
    CHECK(helperOfBuild(dir, sha256Hex(ours), &why).empty() && has(why, "cannot be read"));
    std::filesystem::permissions(dir + "/nexus-claude-auth", std::filesystem::perms::owner_all);
    std::filesystem::remove_all(dir);

    // A placed build's helper is held to that build's own manifest, whichever program asks (helperOfPlacedBuild): two
    // builds with different helpers each pass with their own, and one whose helper's bytes are not the ones its
    // manifest lists is refused, naming the build.
    const std::string buildsDir = "builds_test_placed";
    std::filesystem::remove_all(buildsDir);
    std::filesystem::create_directory(buildsDir);
    auto place = [&](const std::string& helperBytes, bool listHelper) {
        std::vector<Entry> entries{dirEntry("bin"), file("bin/nexus-server", "#!/bin/sh\n", true)};
        if (listHelper) entries.push_back(file("bin/nexus-claude-auth", helperBytes, true));
        Manifest m;
        m.tree = treeHash(entries);
        m.entries = entries;
        const std::string root = buildsDir + "/" + m.tree;
        std::filesystem::create_directories(root + "/bin");
        std::ofstream(root + "/manifest", std::ios::binary) << manifestText(m);
        std::ofstream(root + "/bin/nexus-server", std::ios::binary) << "#!/bin/sh\n";
        if (!helperBytes.empty()) std::ofstream(root + "/bin/nexus-claude-auth", std::ios::binary) << helperBytes;
        return m.tree;
    };
    const std::string before = place("#!/usr/bin/python3 -I\n# the build before\n", true);
    const std::string target = place("#!/usr/bin/python3 -I\n# the target\n", true);
    why.clear();
    CHECK(helperOfPlacedBuild(buildsDir, before, &why) == buildsDir + "/" + before + "/bin/nexus-claude-auth" && why.empty());
    CHECK(helperOfPlacedBuild(buildsDir, target, &why) == buildsDir + "/" + target + "/bin/nexus-claude-auth" && why.empty());
    // Changed after placing: refused, naming the build's manifest as whose digest it was held to.
    std::ofstream(buildsDir + "/" + target + "/bin/nexus-claude-auth", std::ios::binary | std::ios::trunc) << "# other\n";
    CHECK(helperOfPlacedBuild(buildsDir, target, &why).empty() &&
          has(why, "is not the helper build " + target + "'s manifest lists"));
    // A build that lists none and has none: the path, for the driver's own check to name; one there all the same is
    // refused.
    const std::string none = place("", false);
    CHECK(helperOfPlacedBuild(buildsDir, none, &why) == buildsDir + "/" + none + "/bin/nexus-claude-auth");
    std::ofstream(buildsDir + "/" + none + "/bin/nexus-claude-auth", std::ios::binary) << "# stray\n";
    CHECK(helperOfPlacedBuild(buildsDir, none, &why).empty() && has(why, "(sha256 none)"));
    // Not placed, or a manifest that does not read: refused, never run.
    CHECK(helperOfPlacedBuild(buildsDir, std::string(64, 'f'), &why).empty() && has(why, "manifest does not read"));
    std::filesystem::remove_all(buildsDir);
}

// What the disk holds against a build (diskFormatsRefusal), and reading it (readDiskFormats) over MemFs: the store's
// readers and nexus-config's versions, without changing anything (models/rollback/Rollback.tla).
void diskFormats() {
    Formats b1;
    std::string why;
    CHECK(readFormats("format store-record 3 3\nformat store-snapshot 4 4\nformat config 2 2\n", &b1, &why));

    // Empty disk: readable by b1.
    DiskFormats d;
    CHECK(diskFormatsRefusal(b1, kH1, d).empty());

    // Compatible later store (record reader 3, snapshot reader 4, config 2): readable by b1.
    d = DiskFormats{3, 9, 4, 2, "accounts.json"};
    CHECK(diskFormatsRefusal(b1, kH1, d).empty());

    // Breaking store record (reader 5 > b1.writes 3): refused, naming the record and versions.
    d = DiskFormats{5, 4, 4, 2, "accounts.json"};
    std::string ref = diskFormatsRefusal(b1, kH1, d);
    CHECK(has(ref, "store-record") && has(ref, "record 4") && has(ref, "5") && has(ref, kH1));

    // Breaking snapshot (reader 6 > b1.writes 4): refused.
    d = DiskFormats{3, 1, 6, 2, "accounts.json"};
    ref = diskFormatsRefusal(b1, kH1, d);
    CHECK(has(ref, "store-snapshot") && has(ref, "6"));

    // Breaking config (version 3 > b1.writes 2): refused.
    d = DiskFormats{3, 1, 4, 3, "ais.json"};
    ref = diskFormatsRefusal(b1, kH1, d);
    CHECK(has(ref, "config") && has(ref, "ais.json") && has(ref, "3"));

    nexus::store::MemFs fs;
    {
        std::unique_ptr<nexus::store::Store> s;
        CHECK(nexus::store::Store::open(fs, "/srv/store", nexus::store::StoreOptions{}, s).is_ok());
        nexus::store::Change mk;
        mk.kind = nexus::store::Change::Kind::SetInfo;
        mk.info = nexus::store::Info{"ada", "claude", "main", "", "", ""};
        CHECK(s != nullptr && s->commit(1, std::vector<nexus::store::Change>{mk}, "w1", 1).is_ok());
    }
    const auto put = [&](const std::string& path, const std::string& text) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(text.data());
        CHECK(fs.make_dir(nexus::store::dir_of(path)).is_ok());
        CHECK(fs.write_new(path, {p, text.size()}).is_ok());
        CHECK(fs.sync_dir(nexus::store::dir_of(path)).is_ok());
    };
    put("/srv/nexus-config/accounts.json", "{\n  \"version\": 2,\n  \"accounts\": []\n}\n");
    put("/srv/nexus-config/ais.json", "{\n  \"version\": 3,\n  \"ais\": [{\"version\": 9}]\n}\n");
    DiskFormats got;
    const std::uint64_t callsBefore = fs.calls();
    CHECK(readDiskFormats(fs, "/srv", &got).is_ok());
    CHECK(fs.calls() == callsBefore);
    CHECK(got.storeRecordReader == 3 && got.storeRecordSeq == 1 && got.configVersion == 3 &&
          got.configFile == "ais.json");
    CHECK(has(diskFormatsRefusal(b1, kH1, got), "ais.json"));

    // A config file with no top-level version is refused, naming it.
    put("/srv/nexus-config/friends.json", "{\"ais\": [{\"version\": 4}]}\n");
    const nexus::store::Status bad = readDiskFormats(fs, "/srv", &got);
    CHECK(!bad.is_ok() && has(bad.message(), "friends.json"));
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 2) {
        std::fprintf(stderr,
                     "usage: builds_test [sha|manifest|evidence|formats|disk_formats|names|prune|program|helper]\n");
        return 2;
    }
    // No group: every group (the sanitizer jobs run it so).
    const std::string g = argc == 2 ? argv[1] : "all";
    if (g == "all") {
        sha();
        manifest();
        evidence();
        formats();
        diskFormats();
        names();
        prune();
        program();
        helper();
    } else if (g == "helper") {
        helper();
    } else if (g == "sha") {
        sha();
    } else if (g == "manifest") {
        manifest();
    } else if (g == "evidence") {
        evidence();
    } else if (g == "formats") {
        formats();
    } else if (g == "disk_formats") {
        diskFormats();
    } else if (g == "names") {
        names();
    } else if (g == "prune") {
        prune();
    } else if (g == "program") {
        program();
    } else {
        std::fprintf(stderr, "builds_test: no group %s\n", g.c_str());
        return 2;
    }
    if (failures != 0) {
        std::fprintf(stderr, "builds_test %s: %d failed\n", g.c_str(), failures);
        return 1;
    }
    std::printf("builds_test %s: ok\n", g.c_str());
    return 0;
}
