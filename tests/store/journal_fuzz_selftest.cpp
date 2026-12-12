// The journal fuzz target's own test (ctest store_unit_fuzz_checks): its checks (journal_fuzz_check.h) pass on every
// seed with the journal as it is, and catch each fault Journal::open can be built with that changes what it reads
// from the bytes: with each, at least one seed must break a check, or the checks would let that bug through. The seeds
// that stand for a damaged snapshot, a gap after the snapshot, a log that ends before it and a snapshot with no log
// must be refused. The seeds at the highest record number (max-snapshot, max-record) must open, the journal and the
// store refusing the next record cleanly with nothing changed (journal_fuzz_check.cpp), and must reach that number.
//
// The journal's durability faults (NoSync, NoOpenSync, NoFailCut) change what reaches the disk across a crash or a
// failed write, which one open of bytes in memory cannot see: the journal's trace walk under TLC rejects them
// (tests/store/CMakeLists.txt, tlc_journal_trace_*), and they are not asked of these checks.
//
// In memory: no files, time or network.

#include "journal_fuzz_check.h"

#include <cstdio>
#include <set>
#include <string>

using nexus::store::Journal;
namespace fz = nexus::store::fuzz;

int main() {
    const auto seeds = fz::seeds();
    int failed = 0;
    for (const auto& [name, input] : seeds) {
        const std::string broken = fz::check(input);
        if (!broken.empty()) {
            std::printf("FAIL seed %s, the journal as it is: %s\n", name.c_str(), broken.c_str());
            ++failed;
        }
    }
    const std::set<std::string> refused = {"damaged-snapshot", "gap", "log-before-snapshot", "snapshot-no-log"};
    std::set<std::string> seen;
    for (const auto& [name, input] : seeds) {
        if (refused.count(name) == 0)
            continue;
        seen.insert(name);
        if (fz::opens(input)) {
            std::printf("FAIL seed %s: Journal::open opened it\n", name.c_str());
            ++failed;
        }
    }
    for (const auto& [name, input] : seeds) {
        if ((name == "max-snapshot" || name == "max-record") && !fz::opens_at_max(input)) {
            std::printf("FAIL seed %s: does not open at the highest record number\n", name.c_str());
            ++failed;
        }
    }
    if (seen != refused) {
        std::printf("FAIL the seeds lack one of the refused shapes\n");
        ++failed;
    }
    const std::pair<Journal::Fault, const char*> faults[] = {
        {Journal::Fault::AcceptTorn, "AcceptTorn"},       {Journal::Fault::CutTooFar, "CutTooFar"},
        {Journal::Fault::NoTruncate, "NoTruncate"},       {Journal::Fault::NoKeepAside, "NoKeepAside"},
        {Journal::Fault::RefuseCovered, "RefuseCovered"},
    };
    for (const auto& [fault, fault_name] : faults) {
        std::string caught;
        for (const auto& [name, input] : seeds) {
            const std::string broken = fz::check(input, fault);
            if (!broken.empty()) {
                caught = name + ": " + broken;
                break;
            }
        }
        if (caught.empty()) {
            std::printf("FAIL Fault::%s broke no check on any seed\n", fault_name);
            ++failed;
        } else {
            std::printf("ok   Fault::%s caught, seed %s\n", fault_name, caught.c_str());
        }
    }
    if (failed > 0) {
        std::printf("journal_fuzz_selftest: %d failed\n", failed);
        return 1;
    }
    std::printf("journal_fuzz_selftest: %zu seeds pass, %zu refused, 5 faults caught\n", seeds.size(), refused.size());
    return 0;
}
