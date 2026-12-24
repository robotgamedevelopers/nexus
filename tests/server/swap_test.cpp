// Unit tests of the swap's decisions and its few OS calls (src/server/swap.h; docs/builds.md, "The swap";
// models/handover/Handover.tla SrvSwap, Swappable): which builds take a swap (takesSwap) and which a server swaps to
// (swapTarget, over builds placed under this test's working directory), the swap point (swapPointRefusal) and the
// verdict at the end of each round (swapVerdict), the command line exec'd (swapArgv), and the descriptors handed on:
// their kinds checked (checkSwapDescriptors), close-on-exec set and cleared (closeOnExec), and the record's unlinked
// file (writeSwapFile, readSwapFile). No clock (the builds' clock is a constant), no sockets, no network, no exec;
// files only under ./swap_test_work in the working directory.
//
//   swap_test           runs every group
//   swap_test <group>   runs one: decisions target descriptors file

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

#include "server/build_manifest.h"
#include "server/builds.h"
#include "server/swap.h"
#include "server/swap_control.h"
#include "server/swap_record.h"

namespace {

using namespace nexus;
using namespace nexus::server;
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

bool cloexec(int fd) { return (::fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0; }

// Removes `p` whole: a placed build's folders are read-only (builds.h place), so each directory is made writable first.
void removeAll(const fs::path& p) {
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(p, ec))) return;
    if (fs::is_directory(fs::symlink_status(p, ec))) {
        fs::permissions(p, fs::perms::owner_all, fs::perm_options::add, ec);
        for (auto it = fs::recursive_directory_iterator(p, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            std::error_code iec;
            if (fs::is_directory(it->symlink_status(iec)))
                fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add, iec);
        }
    }
    fs::remove_all(p);
}

void testDecisions() {
    // takesSwap: the format stated at this version or later; absent, or stated at an older version, is no.
    builds::Formats none{{"store-record", 3, 1}};
    CHECK(!takesSwap(none));
    CHECK(takesSwap({{std::string(kSwapFormatName), kSwapRecordVersion, kSwapRecordVersion}}));
    CHECK(takesSwap({{std::string(kSwapFormatName), kSwapRecordVersion + 1, kSwapRecordVersion + 1}}));
    CHECK(!takesSwap({{std::string(kSwapFormatName), 0, 0}}));
    const builds::Formats legacy{{kSwapFormatName, 1, 1}};
    CHECK(takesSwap(legacy, 1));
    CHECK(!takesSwap(legacy, 2));
    builds::Formats mine;
    std::string why;
    CHECK(builds::readFormats(builds::thisBuildFormats(), &mine, &why));
    const auto* format = builds::findFormat(mine, kSwapFormatName);
    CHECK(format && format->writes == 2 && format->reader == 2);
    CHECK(takesSwap(mine, 1));
    CHECK(takesSwap(mine));  // this build is swapped to by the next
    // One rule for the preflight and the decoder (swap_format.h readsSwapRecord): this build reads the versions from its
    // oldest to the one it writes, and a target is asked to adopt exactly when, by the same rule, it reads the record
    // this build writes: a later writer reads this version, an older one does not.
    CHECK(readsSwapRecord(kSwapRecordVersion));
    CHECK(!readsSwapRecord(kSwapRecordVersion + 1));
    CHECK(!readsSwapRecord(kSwapRecordOldest - 1));
    for (std::uint32_t writes = 0; writes <= kSwapRecordVersion + 2; ++writes) {
        const builds::Formats target{{std::string(kSwapFormatName), writes, writes}};
        CHECK(takesSwap(target) == readsSwapRecord(kSwapRecordVersion, writes));
    }

    // swapPointRefusal: each block named; at a swap point, empty.
    SwapPoint at;
    CHECK(swapPointRefusal(at).empty());
    SwapPoint p = at;
    p.drivers = "session 3 is starting its driver";
    CHECK(swapPointRefusal(p) == "session 3 is starting its driver");
    p = at;
    p.secretOpen = true;
    CHECK(contains(swapPointRefusal(p), "secret"));
    p = at;
    p.signInRunning = true;
    CHECK(contains(swapPointRefusal(p), "sign-in"));
    p = at;
    p.usageRunning = true;
    CHECK(contains(swapPointRefusal(p), "usage"));
    p = at;
    p.stopsQueued = true;
    CHECK(contains(swapPointRefusal(p), "stop-turn"));
    p = at;
    p.lockHeld = false;
    CHECK(contains(swapPointRefusal(p), "lock"));
    // What the exec would drop or override (models/SwapPoint.tla): a pasted value held for its file, a config push
    // running, and a stop taken in the same round.
    p = at;
    p.secretHeld = true;
    CHECK(contains(swapPointRefusal(p), "held"));
    p = at;
    p.pushRunning = true;
    CHECK(contains(swapPointRefusal(p), "push"));
    // A harness's update step: its pin on the drivers is in memory, and the step's thread would end with the image.
    p = at;
    p.harnessStepRunning = true;
    CHECK(contains(swapPointRefusal(p), "harness update"));
    p = at;
    p.stopping = true;
    CHECK(contains(swapPointRefusal(p), "stopping"));

    // swapVerdict(asked, late, atPoint): every combination; a swap point wins over a deadline passed.
    for (const bool late : {false, true})
        for (const bool atPoint : {false, true}) CHECK(swapVerdict(false, late, atPoint) == SwapVerdict::None);
    CHECK(swapVerdict(true, false, false) == SwapVerdict::Wait);
    CHECK(swapVerdict(true, false, true) == SwapVerdict::Swap);
    CHECK(swapVerdict(true, true, false) == SwapVerdict::Abandon);
    CHECK(swapVerdict(true, true, true) == SwapVerdict::Swap);

    // askSwap: the latest ask decides; a refused one gives up a swap asked before (audit SWAP-16).
    std::string pendingTarget;
    std::string pendingBinary;
    CHECK(!askSwap(&pendingTarget, &pendingBinary, "h1", "/b1"));
    CHECK(pendingTarget == "h1" && pendingBinary == "/b1");
    CHECK(!askSwap(&pendingTarget, &pendingBinary, "h2", "/b2"));
    CHECK(pendingTarget == "h2" && pendingBinary == "/b2");
    CHECK(askSwap(&pendingTarget, &pendingBinary, "h3", ""));
    CHECK(pendingTarget.empty() && pendingBinary.empty());
    CHECK(!askSwap(&pendingTarget, &pendingBinary, "h4", ""));
    CHECK(pendingTarget.empty() && pendingBinary.empty());

    // drainRefusal: taken with no swap pending; refused, naming the target, while one is (Handover.tla SwapNotDraining).
    CHECK(drainRefusal("").empty());
    const std::string refusedDrain = drainRefusal("abc123");
    CHECK(refusedDrain.rfind("ERROR ", 0) == 0);
    CHECK(refusedDrain.find("abc123") != std::string::npos);
    CHECK(refusedDrain.find('\n') == std::string::npos);

    // swapArgv.
    CHECK((swapArgv("/s/builds/h/bin/nexus-server", "/s", 7, false) ==
           std::vector<std::string>{"/s/builds/h/bin/nexus-server", "serve", "--dir", "/s", "--swap", "7"}));
    CHECK((swapArgv("/b/nexus-server", "/s", 12, true) ==
           std::vector<std::string>{"/b/nexus-server", "serve", "--dir", "/s", "--swap", "12", "--swap-back"}));
    // The one program's own executable, as a record names it: the server word, or the exec back would be the window.
    CHECK((swapArgv("/s/builds/h/Nexus.app/Contents/MacOS/Nexus", "/s", 12, true) ==
           std::vector<std::string>{"/s/builds/h/Nexus.app/Contents/MacOS/Nexus", "server", "serve", "--dir", "/s",
                                    "--swap", "12", "--swap-back"}));
    CHECK((swapArgv("/s/builds/h/bin/nexus", "/s", 7, false) ==
           std::vector<std::string>{"/s/builds/h/bin/nexus", "server", "serve", "--dir", "/s", "--swap", "7"}));
}

void writeFile(const fs::path& p, const std::string& text, bool exec) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
    if (exec) fs::permissions(p, fs::perms::owner_all, fs::perm_options::add);
}

// A tree with `formats` as its formats file, placed under `serverDir` (tested when `tested`): its hash.
std::string place(const fs::path& work, const std::string& serverDir, const std::string& name,
                  const std::string& formats, bool tested) {
    const fs::path tree = work / "src" / name;
    writeFile(tree / "bin" / "nexus-server", "#!/bin/sh\necho " + name + "\n", true);
    writeFile(tree / "formats", formats, false);
    std::string hash;
    if (!builds::hashTree(tree.string(), &hash).is_ok()) {
        std::fprintf(stderr, "swap_test: cannot hash %s\n", tree.c_str());
        ++failures;
        return std::string();
    }
    std::string evidence;
    if (tested) {
        const fs::path ev = work / "ev" / name;
        writeFile(ev, builds::evidenceText(builds::Evidence{hash, "pass", "swap_test"}), false);
        evidence = ev.string();
    }
    builds::Options o;
    o.now_ms = [] { return std::uint64_t{0}; };
    o.sleep_ms = [](std::uint64_t) {};
    builds::Builds b(serverDir, o);
    builds::Result r;
    if (b.place(tree.string(), evidence, r) != builds::kExitOk) {
        std::fprintf(stderr, "swap_test: cannot place %s: %s\n", name.c_str(),
                     r.err.empty() ? "?" : r.err.back().c_str());
        ++failures;
    }
    return hash;
}

std::string without(const std::string& text, const std::string& name) {
    std::string out;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        end = end == std::string::npos ? text.size() : end + 1;
        const std::string line = text.substr(at, end - at);
        if (line.rfind("format " + name + " ", 0) != 0) out += line;
        at = end;
    }
    return out;
}

void testTarget() {
    const fs::path work = fs::absolute("swap_test_work/target");
    removeAll(work);
    const std::string serverDir = (work / "server").string();
    fs::create_directories(serverDir + "/builds");
    const std::string formats = builds::thisBuildFormats();
    const std::string good = place(work, serverDir, "good", formats, true);
    const std::string untested = place(work, serverDir, "untested", formats + "# untested\n", false);
    const std::string older = place(work, serverDir, "older", without(formats, kSwapFormatName), true);
    const std::string v1 = place(work, serverDir, "v1", without(formats, kSwapFormatName) +
        "format server-swap 1 1\n", true);
    CHECK(!v1.empty());
    // A build that reads a checked format only up to a version below the reader of what this build writes (audit
    // SWAP-13): it takes a swap, and still is no target, as `current` refuses it.
    builds::Formats mine;
    std::string mineWhy;
    CHECK(builds::readFormats(formats, &mine, &mineWhy));
    std::string behindFormats;
    for (const std::string& name : builds::kCheckedFormats) {
        const builds::Format* f = builds::findFormat(mine, name);
        if (behindFormats.empty() && f != nullptr && f->reader >= 1) {
            behindFormats = without(formats, name) + "format " + name + " " + std::to_string(f->reader - 1) + " " +
                std::to_string(f->reader - 1) + "\n";
        }
    }
    CHECK(!behindFormats.empty());
    const std::string behind = place(work, serverDir, "behind", behindFormats, true);
    CHECK(!good.empty() && !untested.empty() && !older.empty() && !behind.empty());
    CHECK(good != untested && good != older);

    std::string binary;
    std::string why;
    CHECK(swapTarget(serverDir, "", good, &binary, &why));
    CHECK(binary == serverDir + "/builds/" + good + "/bin/nexus-server");

    CHECK(swapTarget(serverDir, "", v1, &binary, &why, 1));
    CHECK(swapTargetStill(serverDir, "", v1, binary, &why, 1));
    // A marked command queued since the request makes the final check refuse this downgrade.
    CHECK(!swapTargetStill(serverDir, "", v1, binary, &why, 2));
    CHECK(contains(why, "version 2"));
    binary.clear();
    CHECK(!swapTarget(serverDir, "", "not-a-hash", &binary, &why));
    CHECK(contains(why, "is not a build's hash"));
    CHECK(binary.empty());
    CHECK(!swapTarget(serverDir, good, good, &binary, &why));
    CHECK(contains(why, "is the build running"));
    CHECK(!swapTarget(serverDir, "", untested, &binary, &why));
    CHECK(contains(why, "untested"));
    CHECK(!swapTarget(serverDir, "", older, &binary, &why));
    CHECK(contains(why, "does not take a swap"));
    binary.clear();
    CHECK(!swapTarget(serverDir, "", behind, &binary, &why));
    CHECK(contains(why, "could not read what the current build wrote"));
    CHECK(binary.empty());
    const std::string absent(good.size(), 'a');
    CHECK(!swapTarget(serverDir, "", absent, &binary, &why));
    CHECK(contains(why, "cannot be swapped to"));
    CHECK(binary.empty());

    // swapBackBinary: a refused swap goes back only to the nexus-server of the placed build the record came from.
    const std::string goodBinary = serverDir + "/builds/" + good + "/bin/nexus-server";
    CHECK(swapBackBinary(serverDir, good, goodBinary, &why));
    CHECK(!swapBackBinary(serverDir, good, "/bin/sh", &why));
    CHECK(contains(why, "is not build " + good + "'s nexus-server"));
    CHECK(!swapBackBinary(serverDir, older, goodBinary, &why));  // another build's binary
    CHECK(contains(why, "is not build " + older));
    CHECK(!swapBackBinary(serverDir, "", goodBinary, &why));
    CHECK(contains(why, "names no placed build"));
    CHECK(!swapBackBinary(serverDir, absent, serverDir + "/builds/" + absent + "/bin/nexus-server", &why));
    CHECK(contains(why, "does not check"));

    // swapTargetStill: checked again at the swap point, the target still is one, by the same binary; a build changed
    // since the request (its program rewritten in place) is no target any more.
    const std::string goodBin = serverDir + "/builds/" + good + "/bin/nexus-server";
    CHECK(swapTargetStill(serverDir, "", good, goodBin, &why));
    CHECK(!swapTargetStill(serverDir, "", good, "/bin/sh", &why));
    CHECK(contains(why, "is no longer"));
    fs::permissions(goodBin, fs::perms::owner_write, fs::perm_options::add);
    writeFile(goodBin, "#!/bin/sh\necho changed\n", true);
    CHECK(!swapTargetStill(serverDir, "", good, goodBin, &why));
    CHECK(contains(why, "cannot be swapped to"));
    removeAll(work);
}

// Run the production control branch. A damaged program at request time rules out a synchronous full check.
// Changing it before releasing the worker proves that the read-back itself was deferred, not just its result.
void testControl(const std::string& dir, const std::string& good) {
    std::string target, binary;
    std::uint64_t deadline = 0;
    Drain drain(100);
    drain.request(1);
    SwapCheck::ReadBack worker;
    std::promise<std::string> done;
    SwapCheck check([&](SwapCheck::ReadBack readBack) {
        worker = std::move(readBack);
        done = std::promise<std::string>();
        return done.get_future();
    });
    SwapControl control{target, binary, check, deadline, drain};
    const auto clock = [] { return std::uint64_t{42}; };
    const std::string program = dir + "/builds/" + good + "/bin/nexus-server";
    const auto rewrite = [&](const std::string& name) {
        fs::permissions(program, fs::perms::owner_write, fs::perm_options::add);
        writeFile(program, "#!/bin/sh\necho " + name + "\n", true);
        fs::permissions(program, fs::perms::owner_write, fs::perm_options::remove);
    };
    // Same size and mode. Only a read-back detects the changed bytes.
    rewrite("oops");
    CHECK(control.request(dir, "", good, kSwapRecordVersion, clock) == "OK\n");
    CHECK(!drain.draining() && deadline == 142);
    CHECK(target == good && binary == program);
    check.look();
    CHECK(check.state() == SwapCheck::State::Running && worker);
    rewrite("good");
    if (worker) done.set_value(worker());
    check.look();
    CHECK(check.state() == SwapCheck::State::Whole);

    worker = {};
    CHECK(control.request(dir, "", good, kSwapRecordVersion, clock) == "OK\n");
    rewrite("oops");
    CHECK(worker);
    if (worker) done.set_value(worker());
    check.look();
    CHECK(check.state() == SwapCheck::State::Damaged);
    rewrite("good");

    worker = {};
    CHECK(contains(control.request(dir, good, good, kSwapRecordVersion, clock), "is the build running"));
    CHECK(!worker && check.state() == SwapCheck::State::None);
    CHECK(target.empty() && binary.empty() && drain.draining());
}

// The `swap` request on the loop (the studio, 2026-12-04): the read-back of the target's bytes is never done inside it.
// A fake clock the read-back advances by the 30 s a 1 GB build's took under load, and a fake thread the test runs:
// the request is answered with the clock where it was, a control request after it is answered before the read-back
// ends, the swap point waits for the read-back, and one ended damaged is reported as such. The inline witness must
// delay both answers by the full read-back and leave no work for the fake thread.
bool checkSwapRequest(SwapCheck::Fault fault, const std::string& serverDir, const std::string& good) {
    std::uint64_t clockMs = 0;
    std::vector<std::string> answered;   // control requests answered, each with the clock when it was
    std::function<std::string()> pending;
    std::promise<std::string> done;
    SwapCheck check([&](SwapCheck::ReadBack readBack) {
        pending = std::move(readBack);
        done = std::promise<std::string>();
        return done.get_future();
    }, fault);
    const auto readBack = [&] {
        clockMs += 30000;   // what hashing every byte of the build costs
        return swapReadBack(serverDir, good);
    };
    // The request: answered from the manifest, the read-back started.
    std::string binary, why;
    CHECK(swapTargetAsked(serverDir, "", good, &binary, &why));
    check.start(good, readBack);
    answered.push_back("swap at " + std::to_string(clockMs));
    // A `status` probe queued behind it, answered on the next pass.
    answered.push_back("status at " + std::to_string(clockMs));
    check.look();
    SwapPoint p;
    p.targetChecking = check.state() != SwapCheck::State::Whole;
    const bool delayed = clockMs != 0;
    if (delayed) {
        CHECK(answered[0] == "swap at 30000");
        CHECK(answered[1] == "status at 30000");
        CHECK(!pending);
        CHECK(check.state() == SwapCheck::State::Whole);
    } else {
        CHECK(answered[0] == "swap at 0");
        CHECK(answered[1] == "status at 0");
        CHECK(pending);
        CHECK(check.state() == SwapCheck::State::Running);
        CHECK(contains(swapPointRefusal(p), "still being read back"));
    }
    // The thread ends; the loop looks, and the swap point comes.
    if (pending) {
        done.set_value(pending());
        pending = nullptr;
    }
    check.look();
    CHECK(check.state() == SwapCheck::State::Whole);
    p.targetChecking = check.state() != SwapCheck::State::Whole;
    CHECK(swapPointRefusal(p).empty());
    CHECK(clockMs == 30000);
    // A read-back that finds the build damaged says so; the server gives the swap up on it.
    check.start(good, [] { return std::string("build x is damaged: bin/nexus-server is not what its manifest lists"); });
    if (pending) {
        done.set_value(pending());
        pending = nullptr;
    }
    check.look();
    CHECK(check.state() == SwapCheck::State::Damaged);
    CHECK(contains(check.why(), "is damaged"));
    // Set aside while it runs: never waited for, and no longer the target.
    check.start(good, readBack);
    check.clear();
    CHECK(check.state() == SwapCheck::State::None);
    return delayed;
}

// Hold the first worker while a burst supersedes it. Only the last request may survive the burst, and even a
// successful abandoned read must never allow the new target to exec.
void checkReplacement() {
    std::vector<std::packaged_task<std::string()>> jobs;
    SwapCheck check([&](SwapCheck::ReadBack read) {
        jobs.emplace_back(std::move(read));
        return jobs.back().get_future();
    });
    check.start("first", [] { return std::string(); });
    for (int i = 0; i != 100; ++i) {
        check.start(std::to_string(i), [i] { return std::to_string(i); });
        check.look();
    }
    CHECK(jobs.size() == 1);
    CHECK(check.state() == SwapCheck::State::Running && check.target() == "99");
    jobs.front()();
    check.look();
    CHECK(jobs.size() == 2);
    CHECK(check.state() == SwapCheck::State::Running && check.why().empty());
    jobs.back()();
    check.look();
    CHECK(check.state() == SwapCheck::State::Damaged && check.why() == "99");

    check.start("active", [] { return std::string("old"); });
    check.start("queued", [] { return std::string("queued"); });
    check.clear();
    jobs.back()();
    check.look();
    CHECK(check.state() == SwapCheck::State::None);
    CHECK(jobs.size() == 3);
    check.start("last", [] { return std::string(); });
    jobs.back()();
    check.look();
    CHECK(check.state() == SwapCheck::State::Whole && check.target() == "last");
}

// The production worker cannot complete until its owner has been destroyed. The gate and both handshakes
// depend only on the order of events. An async future joining in the destructor would deadlock this test.
void checkAbandonedShutdown() {
    auto entered = std::make_shared<std::promise<void>>();
    auto finished = std::make_shared<std::promise<void>>();
    std::promise<void> release;
    {
        SwapCheck check;
        check.start("active", [entered, finished, gate = release.get_future().share()] {
            entered->set_value();
            gate.wait();
            finished->set_value();
            return std::string();
        });
        CHECK(check.state() == SwapCheck::State::Running);
        if (check.state() != SwapCheck::State::Running) return;
        entered->get_future().wait();
        check.clear();
        check.start("queued", [] { return std::string(); });
    }
    release.set_value();
    finished->get_future().wait();
}

// A missing result cannot authorize a swap. A later request can still start a fresh read.
void checkMissingReader() {
    int launches = 0;
    SwapCheck check([&](SwapCheck::ReadBack) {
        if (++launches == 1) return std::future<std::string>{};
        std::promise<std::string> done;
        done.set_value(std::string());
        return done.get_future();
    });
    check.start("first", [] { return std::string(); });
    check.look();
    CHECK(check.state() == SwapCheck::State::Running);
    check.start("next", [] { return std::string(); });
    check.look();
    CHECK(check.state() == SwapCheck::State::Whole && check.target() == "next");
}

void testCheck() {
    checkMissingReader();
    checkReplacement();
    checkAbandonedShutdown();
    const fs::path work = fs::current_path() / "swap_test_work" / "check";
    removeAll(work);
    fs::create_directories(work);
    const std::string serverDir = (work / "server").string();
    fs::create_directories(serverDir + "/builds");
    const std::string good = place(work, serverDir, "good", builds::thisBuildFormats(), true);
    CHECK(!good.empty());
    CHECK(!checkSwapRequest(SwapCheck::Fault::None, serverDir, good));
    CHECK(checkSwapRequest(SwapCheck::Fault::Inline, serverDir, good));
    // swapTargetAsked refuses as swapTarget does, from the manifest alone; and reads no file's bytes: a build whose
    // program changed in place is still asked for (its read-back finds it), never refused on the loop.
    std::string binary, why;
    CHECK(!swapTargetAsked(serverDir, good, good, &binary, &why));
    CHECK(contains(why, "is the build running"));
    CHECK(!swapTargetAsked(serverDir, "", std::string(good.size(), 'a'), &binary, &why));
    CHECK(contains(why, "cannot be swapped to"));
    testControl(serverDir, good);
    const std::string bin = serverDir + "/builds/" + good + "/bin/nexus-server";
    fs::permissions(bin, fs::perms::owner_write, fs::perm_options::add);
    writeFile(bin, "#!/bin/sh\necho changed\n", true);
    CHECK(swapTargetAsked(serverDir, "", good, &binary, &why));
    CHECK(contains(swapReadBack(serverDir, good), "is damaged"));
    removeAll(work);
}

struct Fds {
    std::vector<int> fds;
    ~Fds() {
        for (const int fd : fds) ::close(fd);
    }
    int add(int fd) {
        if (fd >= 0) fds.push_back(fd);
        return fd;
    }
};

void testDescriptors() {
    const fs::path work = fs::absolute("swap_test_work/descriptors");
    removeAll(work);
    fs::create_directories(work / "store");
    Fds held;
    const int store = held.add(::open((work / "store").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    const int dir = held.add(::open(work.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    writeFile(work / "plain", "x", false);
    const int file = held.add(::open((work / "plain").c_str(), O_RDONLY | O_CLOEXEC));
    int in[2];
    int out[2];
    CHECK(::pipe(in) == 0 && ::pipe(out) == 0);
    for (const int fd : {in[0], in[1], out[0], out[1]}) held.add(fd);
    CHECK(store >= 0 && dir >= 0 && file >= 0);

    SwapRecord r;
    r.storeLock = store;
    r.dir = dir;
    SwapSession s;
    s.id = 4;
    SwapProcess proc;
    proc.pid = 100;
    proc.in = in[1];
    proc.out = out[0];
    s.process = proc;
    r.sessions.push_back(s);
    r.sessions.push_back(SwapSession{});  // a session with no process names no descriptor
    r.sessions.back().id = 5;
    SwapService svc;
    svc.name = "mail";
    r.services.push_back(svc);  // no helper running: control -1
    std::string why;
    CHECK(checkSwapDescriptors(r, &why));

    SwapRecord bad = r;
    bad.storeLock = file;
    CHECK(!checkSwapDescriptors(bad, &why));
    CHECK(contains(why, "the store's lock") && contains(why, "is not a directory"));
    bad = r;
    bad.storeLock = -1;
    CHECK(!checkSwapDescriptors(bad, &why));
    CHECK(contains(why, "is not open"));
    bad = r;
    bad.dir = in[0];
    CHECK(!checkSwapDescriptors(bad, &why));
    CHECK(contains(why, "the server's directory"));
    bad = r;
    bad.sessions[0].process->in = dir;
    CHECK(!checkSwapDescriptors(bad, &why));
    CHECK(contains(why, "session 4's driver's input") && contains(why, "is not a pipe"));
    bad = r;
    bad.sessions[0].process->out = file;
    CHECK(!checkSwapDescriptors(bad, &why));
    CHECK(contains(why, "session 4's driver's output"));
    bad = r;
    bad.services[0].control = in[0];  // a pipe where the lifetime socket should be
    CHECK(!checkSwapDescriptors(bad, &why));
    CHECK(contains(why, "service mail's lifetime socket") && contains(why, "is not a socket"));
    // A descriptor closed under the record.
    const int gone = ::dup(in[0]);
    ::close(gone);
    bad = r;
    bad.sessions[0].process->out = gone;
    CHECK(!checkSwapDescriptors(bad, &why));
    CHECK(contains(why, "is not open"));

    // closeOnExec: cleared and set again on each; a closed descriptor names itself.
    const std::vector<int> fds = r.descriptors();
    CHECK(fds.size() == 4);
    CHECK(closeOnExec(fds, false, &why));
    for (const int fd : fds) CHECK(!cloexec(fd));
    CHECK(closeOnExec(fds, true, &why));
    for (const int fd : fds) CHECK(cloexec(fd));
    CHECK(!closeOnExec({store, gone}, false, &why));
    CHECK(contains(why, "descriptor " + std::to_string(gone)));
    CHECK(!cloexec(store));  // the ones before it were done
    removeAll(work);
}

void testFile() {
    const fs::path work = fs::absolute("swap_test_work/file");
    removeAll(work);
    fs::create_directories(work);
    std::string text = "nexus-swap 1\n";
    for (int i = 0; i < 20000; ++i) text += "pending \\x00 line " + std::to_string(i) + "\n";  // past one read
    text += "end\n";
    std::string why;
    const int fd = writeSwapFile(work.string(), text, &why);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(cloexec(fd));                // nothing started before the exec inherits it: the exec clears it
    CHECK(fs::is_empty(work));         // only the descriptor names it
    CHECK(::lseek(fd, 0, SEEK_CUR) == 0);
    std::string back;
    CHECK(readSwapFile(fd, &back, &why));
    CHECK(back == text);
    CHECK(readSwapFile(fd, &back, &why));  // read again from its start (the image exec'd back reads it once more)
    CHECK(back == text);
    ::close(fd);
    CHECK(!readSwapFile(fd, &back, &why));
    CHECK(contains(why, "descriptor " + std::to_string(fd)));
    CHECK(writeSwapFile((work / "absent").string(), text, &why) == -1);
    CHECK(contains(why, "cannot make the swap record's file"));
    removeAll(work);
}

} // namespace

int main(int argc, char** argv) {
    struct Group {
        const char* name;
        void (*run)();
    };
    const Group groups[] = {
        {"decisions", testDecisions}, {"target", testTarget}, {"check", testCheck}, {"descriptors", testDescriptors}, {"file", testFile}};
    bool ran = false;
    for (const Group& g : groups) {
        if (argc > 1 && std::strcmp(argv[1], g.name) != 0) continue;
        g.run();
        ran = true;
    }
    if (!ran) {
        std::fprintf(stderr, "swap_test: no group %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    if (failures != 0) {
        std::fprintf(stderr, "swap_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("swap_test: ok\n");
    return 0;
}
