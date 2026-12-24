// Roadmap row 3.8 (t-sp-after-commit): in-memory side effects apply only after their commit succeeds.
// One check is one site from the row's sweep: a failed store commit is injected with a fault knob the tree
// already has, and the check asserts the right outcome (nothing told, nothing woken, memory as the store says).
// Every check passes on v2 and the suites are in the gate (gate.txt). Each suite is a card on ../common/v1_check.h: one
// case per site, a rig that breaks is exit 2, and finish() prints the card's own lines.
// No real time, sockets or network. Every name in these tests is made up.
#pragma once

#include "../common/v1_check.h"

#include <cstdio>
#include <string>

namespace after_commit {

// site: the sweep id and the file:line it names; its id is the case. want: the right outcome. got: what v2 did.
inline void check(const char* site, bool ok, const std::string& want, const std::string& got) {
    const std::string id = std::string(site).substr(0, std::string(site).find(' '));
    v1p::Case c(id);
    if (CHECK_V1(ok, std::string(site) + "\n\twant: " + want + "\n\tgot:  " + got)) std::printf("PASS\t%s\n", site);
}

// A setup step that must hold for the check to mean anything: a broken setup is a broken rig (exit 2), never a failure.
inline void require(bool ok, const char* site, const std::string& what) {
    SETUP(ok, std::string(site) + ": " + what);
}

inline int finish(const char* suite) {
    v1p::card(suite);
    return v1p::finish();
}

}  // namespace after_commit
