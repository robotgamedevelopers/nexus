// What a person marks keeps a cleanup candidate whole (docs/housekeeping.md, "What a person marks"; v1.0.80's
// b8713e11d, #1941): a .nexus-keep anywhere below a candidate's top, a keep pin anywhere inside it, or a part of it
// the run cannot read (where a mark could hide). The search for a mark follows no link.
//
// Ported from v1.0.80's tests/server/housekeeping_test.cpp: never() (the deep mark and the pin inside, over a
// scripted file system) and posix() (the same on disk, with the link and the unreadable directory). The clock is a
// ManualClock; the on-disk case stays inside this test's working directory.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "check.h"
#include "jobs/jobs.h"

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>
#endif

namespace fs = std::filesystem;
using namespace nexus::app::jobs;

namespace {

constexpr std::int64_t kNow = 1700200000;
constexpr std::int64_t kDay = 86400;

const HkEntryResult* result_for(const std::vector<HkEntryResult>& res, const std::string& path) {
    for (const HkEntryResult& r : res) if (r.path == path) return &r;
    return nullptr;
}

// A scripted file system: each directory's facts and children, and what the run asked to remove.
class ScriptedFs final : public HousekeepFs {
public:
    std::map<std::string, HkFacts> facts_of;
    std::map<std::string, std::set<std::string>> children;
    std::set<std::string> removed;

    void add(const std::string& path, HkFacts f) {
        facts_of[path] = f;
        for (std::string p = path; p.rfind('/') != std::string::npos && p.rfind('/') > 0;) {
            const std::size_t slash = p.rfind('/');
            children[p.substr(0, slash)].insert(p.substr(slash + 1));
            p = p.substr(0, slash);
        }
    }
    std::vector<std::string> dirs(const std::string& dir) override {
        const auto it = children.find(dir);
        if (it == children.end()) return {};
        return {it->second.begin(), it->second.end()};
    }
    HkFacts facts(const std::string& path, bool, bool) override {
        const auto it = facts_of.find(path);
        if (it != facts_of.end()) return it->second;
        HkFacts f;
        f.exists = children.count(path) > 0;
        return f;
    }
    // Paths whose set-aside copy gains a mark as it is set aside (a mark made between the claim's search and the erase).
    std::set<std::string> mark_while_aside;

    bool set_aside(const std::string& path, const std::string& to, std::string&) override {
        const auto it = facts_of.find(path);
        if (it == facts_of.end()) return false;
        facts_of[to] = it->second;
        facts_of.erase(path);
        const std::string first = origin.count(path) ? origin[path] : path;
        origin.erase(path);
        if (to != first) origin[to] = first;
        if (mark_while_aside.count(path)) facts_of[to].keep_inside = true;
        return true;
    }
    bool erase(const std::string& path, std::string&) override {
        removed.insert(origin.count(path) ? origin[path] : path);
        facts_of.erase(path);
        return true;
    }

private:
    std::map<std::string, std::string> origin;  // a set-aside path's first name
};

// A build tree a week quiet, at `path`, whose source is its parent (proj/build with source proj, v1.0.80's rule):
// removable unless something keeps it.
HkFacts build_tree(const std::string& path) {
    HkFacts f;
    f.exists = true;
    f.cmake_cache = true;
    f.resolved = path;
    f.cmake_home = path.substr(0, path.rfind('/'));
    f.newest_mtime = kNow - 7 * kDay;
    return f;
}

void scripted_deep_mark_and_inner_pin() {
    std::printf("-- scripted_deep_mark_and_inner_pin\n");
    const std::string root = "/work/root";
    ScriptedFs sfs;
    sfs.add(root + "/ada/proj/build", build_tree(root + "/ada/proj/build"));
    // build/sub/.nexus-keep: the facts' deep search found a mark below the top.
    HkFacts deep = build_tree(root + "/ada/w/build");
    deep.keep_inside = true;
    sfs.add(root + "/ada/w/build", deep);
    // A keep pin below a build tree's top: the tree is not a candidate. Nor is any directory the pin sits in walked
    // (v1.0.80's managed(): a path is managed only when no kept path is within it), so bob's other tree stays too;
    // the root itself is walked whatever it holds.
    sfs.add(root + "/bob/v/build", build_tree(root + "/bob/v/build"));
    sfs.add(root + "/bob/v/build/important", HkFacts{});
    sfs.add(root + "/bob/other/build", build_tree(root + "/bob/other/build"));
    sfs.add(root + "/cy/build", build_tree(root + "/cy/build"));

    ManualClock clock(kNow);
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    Housekeeper hk(clock, audit, sfs);
    HkSettings st;
    st.home = "/nonexistent-home";
    st.roots = {root};
    st.keep = {root + "/bob/v/build/important/"};  // a trailing slash names the same path
    std::vector<HkEntryResult> res;
    CHECK_OK(hk.run(st, "timer", res));

    CHECK(sfs.removed.count(root + "/ada/proj/build") == 1);  // the control: nothing keeps it
    CHECK(sfs.removed.count(root + "/cy/build") == 1);  // a pin under the root does not keep the root's other trees
    CHECK(sfs.removed.count(root + "/bob/other/build") == 0);  // but every directory it sits in is not walked
    CHECK(sfs.removed.count(root + "/ada/w/build") == 0);
    const HkEntryResult* w = result_for(res, root + "/ada/w/build");
    CHECK(w != nullptr && w->outcome == "kept");
    CHECK(w != nullptr && w->reason.find(".nexus-keep is inside it") != std::string::npos);
    CHECK(sfs.removed.count(root + "/bob/v/build") == 0);
    CHECK(sfs.removed.count(root + "/bob/v/build/important") == 0);
    const HkEntryResult* v = result_for(res, root + "/bob/v/build");
    CHECK(v == nullptr || v->outcome == "kept");

    // A dry run says the same: a kept tree is never "would remove".
    sfs.removed.clear();
    st.dry_run = true;
    CHECK_OK(hk.run(st, "timer", res));
    for (const char* p : {"/ada/w/build", "/bob/v/build"}) {
        const HkEntryResult* r = result_for(res, root + p);
        CHECK(r == nullptr || r->outcome == "kept");
    }
    CHECK(sfs.removed.empty());
}

// A mark made after the claim's search, while the tree is set aside: the second search finds it and the tree goes back.
void scripted_mark_made_while_set_aside() {
    std::printf("-- scripted_mark_made_while_set_aside\n");
    const std::string root = "/work/root";
    ScriptedFs sfs;
    sfs.add(root + "/ada/late/build", build_tree(root + "/ada/late/build"));
    sfs.add(root + "/ada/plain/build", build_tree(root + "/ada/plain/build"));
    sfs.mark_while_aside.insert(root + "/ada/late/build");
    ManualClock clock(kNow);
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    Housekeeper hk(clock, audit, sfs);
    HkSettings st;
    st.home = "/nonexistent-home";
    st.roots = {root};
    std::vector<HkEntryResult> res;
    CHECK_OK(hk.run(st, "timer", res));
    CHECK(sfs.removed.count(root + "/ada/plain/build") == 1);
    CHECK(sfs.removed.count(root + "/ada/late/build") == 0);
    CHECK(sfs.facts_of.count(root + "/ada/late/build") == 1);  // put back under its own name
    const HkEntryResult* late = result_for(res, root + "/ada/late/build");
    CHECK(late != nullptr && late->outcome == "kept");
    CHECK(late != nullptr && late->reason.find("appeared in it while it was set aside") != std::string::npos);
}

// The build-tree rule, as v1.0.80 (housekeeping.cpp:204): a tree is a build tree when its source is not inside it.
void scripted_build_tree_rule() {
    std::printf("-- scripted_build_tree_rule\n");
    const std::string root = "/work/root";
    ScriptedFs sfs;
    sfs.add(root + "/ada/proj/build", build_tree(root + "/ada/proj/build"));  // source is its parent: removed
    HkFacts self = build_tree(root + "/ada/self/build");
    self.cmake_home = root + "/ada/self/build";  // in-source: its source is itself
    sfs.add(root + "/ada/self/build", self);
    HkFacts holds = build_tree(root + "/ada/holds/build");
    holds.cmake_home = root + "/ada/holds/build/src";  // its source is inside it
    sfs.add(root + "/ada/holds/build", holds);
    ManualClock clock(kNow);
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    Housekeeper hk(clock, audit, sfs);
    HkSettings st;
    st.home = "/nonexistent-home";
    st.roots = {root};
    std::vector<HkEntryResult> res;
    CHECK_OK(hk.run(st, "timer", res));
    CHECK(sfs.removed.count(root + "/ada/proj/build") == 1);
    CHECK(sfs.removed.count(root + "/ada/self/build") == 0);
    CHECK(sfs.removed.count(root + "/ada/holds/build") == 0);
}

#if !defined(_WIN32)
void posix_deep_mark_inner_pin_link_and_unreadable() {
    std::printf("-- posix_deep_mark_inner_pin_link_and_unreadable\n");
    const fs::path base = fs::absolute("work/hk-keep");
    fs::remove_all(base);
    // The control, and a keep mark deep inside a build tree, and a keep pin deep inside another.
    fs::create_directories(base / "root/ada/proj/build");
    fs::create_directories(base / "root/ada/k/build/sub/deeper");
    fs::create_directories(base / "root/bob/p/build/important");
    // A link inside a build tree to a marked directory outside it is not followed: it neither keeps the tree nor is
    // its target touched.
    fs::create_directories(base / "outside/marked");
    fs::create_directories(base / "root/ada/l/build");
    // A directory in a build tree that cannot be read: a mark in it could not be seen, so the tree is kept.
    fs::create_directories(base / "root/ada/u/build/locked");
    // A 0400 directory in a build tree: its names list, but nothing in it can be examined, and a mark sits two levels
    // below the build tree's top (erase would fchmod it open and delete the mark).
    fs::create_directories(base / "root/ada/r/build/sub/sub2");
    // In-source builds are never build trees: one whose source is the folder itself, one whose source is inside it.
    fs::create_directories(base / "root/ada/ins/build");
    fs::create_directories(base / "root/ada/ins2/build/src");
    auto write = [](const fs::path& p, const std::string& text) { std::ofstream(p) << text; };
    const std::string root = (base / "root").string();
    // proj/build with its source at proj, the usual layout (v1.0.80's rule: the source is not inside the build tree).
    for (const char* proj : {"ada/proj", "ada/k", "bob/p", "ada/l", "ada/u", "ada/r"}) {
        const fs::path b = base / "root" / proj / "build";
        write(b / "CMakeCache.txt", "# cache\nCMAKE_HOME_DIRECTORY:INTERNAL=" + (base / "root" / proj).string() + "\n");
        write(b / "big.o", std::string(8192, 'x'));
    }
    write(base / "root/ada/ins/build/CMakeCache.txt",
          "CMAKE_HOME_DIRECTORY:INTERNAL=" + (base / "root/ada/ins/build").string() + "\n");
    write(base / "root/ada/ins/build/main.cpp", "int main() {}\n");
    write(base / "root/ada/ins2/build/CMakeCache.txt",
          "CMAKE_HOME_DIRECTORY:INTERNAL=" + (base / "root/ada/ins2/build/src").string() + "\n");
    write(base / "root/ada/ins2/build/src/main.cpp", "int main() {}\n");
    write(base / "root/ada/r/build/sub/sub2/.nexus-keep", "");
    write(base / "root/ada/k/build/sub/deeper/a.o", "x");
    write(base / "root/ada/k/build/sub/.nexus-keep", "");
    write(base / "root/bob/p/build/important/result.txt", "keep me");
    write(base / "outside/marked/.nexus-keep", "");
    write(base / "outside/marked/precious.txt", "keep me");
    fs::create_directory_symlink(base / "outside/marked", base / "root/ada/l/build/link");
    // Every file and directory dated a week before kNow (deepest first, so a parent's time is set after its children).
    std::vector<fs::path> all;
    for (const auto& e : fs::recursive_directory_iterator(base)) {
        if (!e.is_symlink()) all.push_back(e.path());
    }
    std::sort(all.begin(), all.end(), [](const fs::path& a, const fs::path& b) { return a.string() > b.string(); });
    const struct utimbuf old_times{static_cast<time_t>(kNow - 7 * kDay), static_cast<time_t>(kNow - 7 * kDay)};
    for (const fs::path& p : all) CHECK(::utime(p.c_str(), &old_times) == 0);
    CHECK(::chmod((base / "root/ada/u/build/locked").c_str(), 0) == 0);
    CHECK(::chmod((base / "root/ada/r/build/sub").c_str(), 0400) == 0);

    ManualClock clock(kNow);
    MemoryAuditSink sink;
    AuditLog audit(clock, &sink);
    auto hkfs = make_posix_housekeep_fs({}, {root});
    Housekeeper hk(clock, audit, *hkfs);
    HkSettings st;
    st.home = "/nonexistent-home";
    st.roots = {root};
    st.keep = {root + "/bob/p/build/important"};
    std::vector<HkEntryResult> res;
    CHECK_OK(hk.run(st, "timer", res));

    CHECK(!fs::exists(base / "root/ada/proj/build"));  // the control is removed
    CHECK(fs::exists(base / "root/ada/k/build/sub/.nexus-keep"));  // a keep mark deep in a build tree stays
    CHECK(fs::exists(base / "root/ada/k/build/sub/deeper/a.o"));  // and what is below it
    CHECK(fs::exists(base / "root/ada/k/build/CMakeCache.txt"));  // and the build tree holding it
    const HkEntryResult* k = result_for(res, root + "/ada/k/build");
    CHECK(k != nullptr && k->outcome == "kept");
    CHECK(fs::exists(base / "root/bob/p/build/important/result.txt"));  // a keep pin deep in a build tree stays
    CHECK(fs::exists(base / "root/bob/p/build/CMakeCache.txt"));  // and the build tree holding it
    CHECK(!fs::exists(base / "root/ada/l/build"));  // a link to a marked directory outside does not keep a tree
    CHECK(fs::exists(base / "outside/marked/precious.txt"));  // and the link's target is untouched
    // As root every directory reads, so there is nothing hidden to keep for (v1's test has the same exemption).
    CHECK(::geteuid() == 0 || fs::exists(base / "root/ada/u/build/CMakeCache.txt"));
    if (::geteuid() != 0) {
        const HkEntryResult* u = result_for(res, root + "/ada/u/build");
        CHECK(u != nullptr && u->outcome == "kept");
    }

    // A 0400 directory you own that the search cannot examine keeps its tree (as root it can, and finds the mark).
    const HkEntryResult* r = result_for(res, root + "/ada/r/build");
    CHECK(r != nullptr && r->outcome == "kept");
    CHECK(fs::exists(base / "root/ada/r/build/CMakeCache.txt"));
    // In-source builds stay: never classified as build trees, so never candidates.
    CHECK(fs::exists(base / "root/ada/ins/build/main.cpp"));
    CHECK(fs::exists(base / "root/ada/ins2/build/src/main.cpp"));
    CHECK(result_for(res, root + "/ada/ins/build") == nullptr);
    CHECK(result_for(res, root + "/ada/ins2/build") == nullptr);

    ::chmod((base / "root/ada/r/build/sub").c_str(), 0755);
    CHECK(fs::exists(base / "root/ada/r/build/sub/sub2/.nexus-keep"));
    if (fs::exists(base / "root/ada/u/build/locked")) ::chmod((base / "root/ada/u/build/locked").c_str(), 0755);
    fs::remove_all(base);
}
#endif

}  // namespace

int main() {
    fs::remove_all("work");
    fs::create_directories("work");
    scripted_deep_mark_and_inner_pin();
    scripted_mark_made_while_set_aside();
    scripted_build_tree_rule();
#if !defined(_WIN32)
    posix_deep_mark_inner_pin_link_and_unreadable();
#endif
    fs::remove_all("work");
    return check::finish("app_jobs_housekeep_keep_test");
}
