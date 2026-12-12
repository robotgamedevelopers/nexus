// libFuzzer target: the journal's recovery, which parses the log's records (and the snapshot) from the bytes a crash,
// a damaged disk or a bad restore left (Journal::open, src/store/journal.cpp), and the store's open over it
// (Store::open, which replays each record and the snapshot through its own decoders, src/store/store.cpp).
//
// The input is a store directory (journal_fuzz.h); the checks are journal_fuzz_check.h's (a reference reading of the
// same bytes, and what journal.h promises of an open), and a broken one aborts with what broke. The store's sources
// are built again for this program with SanitizerCoverage (tests/store/CMakeLists.txt, nexus_store_fuzz), so libFuzzer
// is led by the parser's own branches.
//
// Built with NEXUS_FUZZ=ON (clang): CMakeLists.txt. docs/ci-tiers.md, "Sanitizers and fuzzing" says how to run it.

#include "journal_fuzz_check.h"

#include <cstdio>
#include <cstdlib>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string broken = nexus::store::fuzz::check(std::span<const std::uint8_t>(data, size));
    if (!broken.empty()) {
        std::fprintf(stderr, "journal_fuzz: %s\n", broken.c_str());
        std::abort();
    }
    return 0;
}
