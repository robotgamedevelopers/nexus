// Functional tests of store format against rollback (src/server/builds.h `readDiskFormats`, src/store/store.h,
// src/server/durable.h; models/rollback/Rollback.tla): real POSIX files and OS locks in an isolated scratch directory
// (never touching real ~/.nexus).
//
// Usage: rollback_functional <case> <dir>

#include "server/builds.h"
#include "server/durable.h"
#include "store/codec.h"
#include "store/fs.h"
#include "store/journal.h"
#include "store/store.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>

namespace fs = std::filesystem;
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

bool has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

fs::path root;

void removeAll(const fs::path& p) {
    std::error_code ec;
    const fs::file_status top = fs::symlink_status(p, ec);
    if (ec || !fs::exists(top)) {
        return;
    }
    if (fs::is_directory(top)) {
        fs::permissions(p, fs::perms::owner_all, fs::perm_options::add, ec);
    }
    ec.clear();
    for (auto it = fs::recursive_directory_iterator(p, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        std::error_code iec;
        const fs::file_status st = it->symlink_status(iec);
        if (!iec && fs::is_directory(st)) {
            fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add, iec);
        } else if (!iec && fs::is_regular_file(st)) {
            fs::permissions(it->path(), fs::perms::owner_write, fs::perm_options::add, iec);
        }
    }
    ec.clear();
    fs::remove_all(p, ec);
    if (ec) {
        std::fprintf(stderr, "cannot remove %s: %s\n", p.c_str(), ec.message().c_str());
        ++failures;
    }
}

void writeFile(const fs::path& p, const std::string& text, bool exec = false, int mode = -1) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    if (!out) {
        std::fprintf(stderr, "cannot write %s\n", p.c_str());
        removeAll(root);
        std::exit(1);
    }
    if (mode >= 0) {
        ::chmod(p.c_str(), static_cast<mode_t>(mode));
    } else {
        fs::permissions(p, exec ? fs::perms(0755) : fs::perms(0644));
    }
}

fs::path makeBuildTree(const std::string& name, const std::string& formatsText) {
    const fs::path t = root / "trees" / name;
    removeAll(t);
    writeFile(t / "bin" / "nexus-server", "#!/bin/sh\necho " + name + "\n", true);
    writeFile(t / "drivers" / "claude" / "main.js", "// " + name + "\n");
    writeFile(t / "formats", formatsText);
    return t;
}

std::string placeTestedBuild(builds::Builds& b, const std::string& name, const std::string& formatsText) {
    const fs::path tree = makeBuildTree(name, formatsText);
    std::string h;
    CHECK(builds::hashTree(tree.string(), &h).is_ok());
    const fs::path ev = root / "trees" / (name + ".evidence");
    writeFile(ev, builds::evidenceText(builds::Evidence{h, "pass", "functional"}));
    builds::Result r;
    CHECK(b.place(tree.string(), ev.string(), r) == builds::kExitOk);
    return h;
}

void caseRollbackFormats() {
    const fs::path serverDir = root / "srv";
    fs::create_directories(serverDir);
    ::chmod(serverDir.c_str(), 0700);

    builds::Builds b(serverDir.string(), builds::Options{});
    const std::string hBase = placeTestedBuild(
        b, "b-3-3",
        "format store-record 3 3\nformat store-snapshot 4 4\nformat config 2 2\nformat link 4 1\nformat driver-protocol 1 1\n");
    const std::string hCompat = placeTestedBuild(
        b, "b-5-3",
        "format store-record 5 3\nformat store-snapshot 5 4\nformat config 2 2\nformat link 4 1\nformat driver-protocol 1 1\n");
    const std::string hBreak = placeTestedBuild(
        b, "b-5-5",
        "format store-record 5 5\nformat store-snapshot 5 5\nformat config 2 2\nformat link 4 1\nformat driver-protocol 1 1\n");
    const std::string hCfg3 = placeTestedBuild(
        b, "b-cfg-3",
        "format store-record 3 3\nformat store-snapshot 4 4\nformat config 3 3\nformat link 4 1\nformat driver-protocol 1 1\n");

    builds::Result r;
    CHECK(b.makeCurrent(hBase, r) == builds::kExitOk);

    auto pfs = store::make_posix_fs();
    std::string why;
    {
        DurableStore ds;
        CHECK(ds.open(*pfs, (serverDir / "store").string(), &why));
        const sync::SessionChange mk = sync::infoChange(sync::SessionInfo{"ada", "claude", "main", "opus", "high", ""});
        const sync::SessionChange u1{
            std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::Person, "written on N", true}), ""};
        CHECK(ds.commit(1, {mk, u1}, "win-1", 1, &why));
    }

    // 4a. Upgrade N (3/3) -> N+1 (5/3), write format-5 records (reader=3) with appended fields, unknown entry kind 7,
    // and an unknown-change-only record (`Change::Kind = 9`) on session 1; roll back to N and replay via DurableStore.
    CHECK(b.makeCurrent(hCompat, r) == builds::kExitOk);
    {
        std::unique_ptr<store::FileLock> lk;
        CHECK(pfs->lock((serverDir / "store").string(), store::LockMode::Exclusive, lk).is_ok());
        store::Journal j(*pfs, (serverDir / "store").string());
        store::Journal::Recovery rec;
        CHECK(j.open(rec).is_ok());

        // Record 1 from N+1: unknown entry kind 7 + appended entry field + appended record tail.
        {
            store::Writer w;
            w.u8(5);
            w.u8(3);
            w.u64(1);
            w.u32(1);
            w.u8(std::uint8_t(store::Change::Kind::Append));
            store::Writer entry;
            entry.u8(7);
            entry.u8(1);
            entry.str("future artifact card");
            entry.u64(42);
            store::Writer frame;
            frame.bytes(entry.out());
            w.bytes(frame.out());
            w.str("win-1");
            w.u64(2);
            w.str("appended-record-metadata");
            CHECK(j.append(w.out()).is_ok());
        }
        // Record 2 from N+1: ONLY an unknown Change::Kind (9) on session 1 with client counter 3.
        {
            store::Writer w;
            w.u8(5);
            w.u8(3);
            w.u64(1);
            w.u32(1);
            w.u8(9);
            store::Writer frame;
            frame.str("session-pin-state");
            w.bytes(frame.out());
            w.str("win-1");
            w.u64(3);
            CHECK(j.append(w.out()).is_ok());
        }
        CHECK(j.sync().is_ok());
    }

    CHECK(b.back(r) == builds::kExitOk);
    {
        DurableStore ds;
        CHECK(ds.open(*pfs, (serverDir / "store").string(), &why));
        CHECK(ds.report().skipped >= 3);
        CHECK(ds.applied("win-1") == 3);
        const sync::StoredSession* ses = ds.find(1);
        CHECK(ses != nullptr && ses->transcript.size() == 2);
        if (ses != nullptr && ses->transcript.size() == 2) {
            CHECK(ses->transcript[0]->kind == EntryKind::Person);
            CHECK(ses->transcript[0]->text == "written on N");
            CHECK(ses->transcript[1]->kind == EntryKind::Notice);
            CHECK(ses->transcript[1]->text == "future artifact card");
        }
        // Build N continues committing to the same store cleanly.
        const sync::SessionChange u2{
            std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::Person, "written after rollback", true}),
            ""};
        CHECK(ds.commit(1, {u2}, "win-1", 4, &why));
    }

    // 4b. Upgrade N (3/3) -> B3 (5/5), B3 crashes BEFORE writing format 5 -> `builds back` to N SUCCEEDS!
    CHECK(b.makeCurrent(hBreak, r) == builds::kExitOk);
    CHECK(b.back(r) == builds::kExitOk);

    // 4c. Upgrade N -> B3 (5/5), B3 DOES write a reader=5 record -> `builds back` refuses (exit 3), and multi-hop
    // B3 -> B2 (5/3) -> B1 (3/3) also refuses until B2 compacts the store to reader <= 4!
    CHECK(b.makeCurrent(hBreak, r) == builds::kExitOk);
    {
        std::unique_ptr<store::FileLock> lk;
        CHECK(pfs->lock((serverDir / "store").string(), store::LockMode::Exclusive, lk).is_ok());
        store::Journal j(*pfs, (serverDir / "store").string());
        store::Journal::Recovery rec;
        CHECK(j.open(rec).is_ok());
        store::Writer w;
        w.u8(5);
        w.u8(5);
        w.u64(1);
        w.u32(1);
        w.u8(std::uint8_t(store::Change::Kind::Enqueue));
        store::Writer frame;
        frame.str("breaking-prompt");
        w.bytes(frame.out());
        w.str("");
        w.u64(0);
        CHECK(j.append(w.out()).is_ok());
        CHECK(j.sync().is_ok());
    }
    CHECK(b.back(r) == builds::kExitRefused);
    CHECK(!r.err.empty() && has(r.err[0], "store-record") && has(r.err[0], "requires a reader of at least 5"));

    // Multi-hop: B3 (5/5) -> B2 (5/3) is allowed, then B2 (5/3) -> B1 (3/3) is REFUSED while reader 5 is in the log!
    CHECK(b.makeCurrent(hCompat, r) == builds::kExitOk);
    CHECK(b.makeCurrent(hBase, r) == builds::kExitRefused);
    CHECK(!r.err.empty() && has(r.err[0], "store-record") && has(r.err[0], "requires a reader of at least 5"));

    // Once B2 compacts the store into a snapshot with reader = 4 (clearing the reader=5 log record), B2 -> B1 succeeds!
    {
        std::unique_ptr<store::FileLock> lk;
        CHECK(pfs->lock((serverDir / "store").string(), store::LockMode::Exclusive, lk).is_ok());
        store::Journal j(*pfs, (serverDir / "store").string());
        store::Journal::Recovery rec;
        CHECK(j.open(rec).is_ok());
        store::Writer snap;
        snap.u8(5);
        snap.u8(4);
        snap.u64(2);
        snap.u32(1);
        {
            store::Writer s;
            s.u64(1);
            for (const char* f : {"ada", "claude", "main", "opus", "high"}) {
                s.str(f);
            }
            s.u32(1);
            {
                store::Writer e;
                e.u8(0);
                e.u8(1);
                e.str("compacted by B2");
                s.bytes(e.out());
            }
            s.u32(0);
            s.u64(1);
            s.u64(0);
            s.str("");
            s.u32(0);
            s.u8(0);
            s.str("");
            s.str("");
            s.str("b2-extra-session-tail");
            snap.bytes(s.out());
        }
        snap.u32(0);
        CHECK(j.compact(snap.out()).is_ok());
    }
    CHECK(b.makeCurrent(hBase, r) == builds::kExitOk);
    {
        DurableStore ds;
        CHECK(ds.open(*pfs, (serverDir / "store").string(), &why));
        const sync::StoredSession* ses = ds.find(1);
        CHECK(ses != nullptr && ses->transcript.size() == 1 && ses->transcript[0]->text == "compacted by B2");
    }

    // 4d. Config version 3 in nexus-config/accounts.json refuses rollback from hCfg3 (3/3) to hBase (2/2).
    builds::Result rCfg;
    CHECK(b.makeCurrent(hCfg3, rCfg) == builds::kExitOk);
    writeFile(serverDir / "nexus-config" / "accounts.json", "{\"version\": 3, \"accounts\": []}\n", false, 0600);
    rCfg = builds::Result{};
    CHECK(b.back(rCfg) == builds::kExitRefused);
    CHECK(!rCfg.err.empty() && has(rCfg.err[0], "accounts.json") && has(rCfg.err[0], "requires a reader of at least 3"));
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: rollback_functional <case> <dir>\n");
        return 2;
    }
    const std::string which = argv[1];
    root = fs::path(argv[2]);
    removeAll(root);
    fs::create_directories(root);
    struct CleanGuard {
        ~CleanGuard() { removeAll(root); }
    } clean;

    if (which == "rollback_formats") {
        caseRollbackFormats();
    } else {
        std::fprintf(stderr, "unknown case: %s\n", which.c_str());
        return 2;
    }

    if (failures != 0) {
        std::fprintf(stderr, "rollback_functional (%s): %d check(s) failed\n", which.c_str(), failures);
        return 1;
    }
    std::printf("rollback_functional (%s): all checks passed\n", which.c_str());
    return 0;
}
