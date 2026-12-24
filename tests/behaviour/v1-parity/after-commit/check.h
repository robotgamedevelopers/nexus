// Roadmap row 3.8 (t-sp-after-commit): in-memory side effects apply only after their commit succeeds.
// One check is one site from the row's sweep: a failed store commit is injected with a fault knob the tree
// already has, and the check asserts the right outcome (nothing told, nothing woken, memory as the store says).
// Every check fails on v2 today; each suite is marked v1-parity-expected-fail in expected-fail.tsv with its count
// of passing checks, so a fix that makes one pass must raise the count in the same pull request.
// No real time, sockets or network. Every name in these tests is made up.
#pragma once

#include "../common/parity_line.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace after_commit {

struct Tally {
    long long passed = 0;
    long long failed = 0;
};

inline Tally& tally() {
    static Tally t;
    return t;
}

// site: the sweep id and the file:line it names. want: the right outcome. got: what v2 did.
inline void check(const char* site, bool ok, const std::string& want, const std::string& got) {
    if (ok) {
        ++tally().passed;
        std::printf("PASS\t%s\n", site);
    } else {
        ++tally().failed;
        std::printf("FAIL\t%s\n\twant: %s\n\tgot:  %s\n", site, want.c_str(), got.c_str());
    }
    std::fflush(stdout);
}

// A setup step that must hold for the check to mean anything. A broken setup is not an expected failure: the
// suite stops with exit 2 and the inverse step says so, rather than counting it as one of the row's failures.
inline void require(bool ok, const char* site, const std::string& what) {
    if (ok) return;
    std::fprintf(stderr, "SETUP\t%s\t%s\n", site, what.c_str());
    std::fflush(stderr);
    std::exit(2);
}

inline int finish(const char* suite) {
    parity_line(suite, tally().passed, tally().failed);
    return tally().failed == 0 ? 0 : 1;
}

}  // namespace after_commit
