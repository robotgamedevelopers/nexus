// A planted card for inverse_step_selftest.py: a card built on v1_check.h whose outcome its one argument chooses, so the
// self-test can feed the inverse step the real helper's lines and exit codes. Not a parity card: it is never marked.
//
//   exact      three checks pass, one listed case fails: exit 1, the expected failure at floor 3
//   setup      the rig fails before any check: exit 2, no PARITY line
//   unlisted   a case fails that the list does not name
//   unmatched  the list names a case that never ran
//   passes     a listed case passes
//   all-pass   every check passes: exit 0
//   leak       exact, then a LeakSanitizer-style report after the PARITY line and exit 23
//   ubsan      exact, with a "runtime error:" line after the PARITY line (exit 1)
//   abort      exact, then abort() after the PARITY line
//   early-zero returns 0 right after card(): no check, no V1-CARD or PARITY line (a gate card that does nothing)
#include "v1_check.h"

#include <cstdio>
#include <cstdlib>
#include <string>

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    v1p::card("v1_parity_planted");
    if (mode == "early-zero") return 0;
    if (mode == "setup") SETUP(false, "the planted rig does not open");
    if (mode == "unmatched") {
        v1p::expected_fail({{"b", "b fails today"}, {"never-ran", "a case this card does not have"}});
    } else if (mode != "all-pass") {
        v1p::expected_fail({{"b", "b fails today"}});
    }
    {
        v1p::Case a("a");
        CHECK_V1(true, "a holds");
        CHECK_V1(true, "a holds again");
    }
    {
        v1p::Case b("b");
        CHECK_V1(true, "b's first step holds");
        CHECK_V1(mode == "passes" || mode == "all-pass", "b's v1 behaviour");
    }
    if (mode == "unlisted") {
        v1p::Case c("c");
        CHECK_V1(false, "c fails and is not listed");
    }
    const int rc = v1p::finish();
    if (mode == "leak") {
        std::fprintf(stderr, "\n==4242==ERROR: LeakSanitizer: detected memory leaks\n\nSUMMARY: AddressSanitizer: 64 byte(s) "
                             "leaked in 1 allocation(s).\n");
        std::fflush(nullptr);
        std::_Exit(23);
    }
    if (mode == "ubsan") {
        std::fprintf(stderr, "planted.cpp:1:1: runtime error: signed integer overflow\n");
        std::fflush(nullptr);
    }
    if (mode == "abort") {
        std::fflush(nullptr);
        std::abort();
    }
    return rc;
}
