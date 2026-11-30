// Drives the real nexus::ReloadAttempts (src/client_reload_attempts.h) with a seeded random walk and writes the trace
// as a TLA+ module (ReloadRetryTraceData.tla) for models/ReloadRetryTrace.tla, under which TLC checks that the trace is
// a behaviour of models/ReloadRetry.tla.
//
//   reload_walk <seed> <steps> <out.tla> [--faulty-seen]
//
// Around the attempts stand stand-ins for what client_reload.mm runs: installs (the window's own revision or one of two
// others, each a new marker), checks (the folder watcher and the retry timer) and each try's outcome, with a clock that
// moves by steps drawn from the seed. No time, no files but the trace.
//
// --faulty-seen walks attempts that give up on an install at its first failure, as the window did when it marked an
// install seen before trying it. TLC must reject its traces.

#include "client_reload_attempts.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

using namespace nexus;

struct Rng {
    std::uint64_t state;
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    std::uint64_t below(std::uint64_t n) { return next() % n; }
};

std::string revisionText(int r) { return std::string(64, static_cast<char>('0' + r)); }

const char* stateName(ReloadState s) {
    switch (s) {
    case ReloadState::Loaded: return "loaded";
    case ReloadState::Incompatible: return "incompatible";
    case ReloadState::Trying: return "trying";
    case ReloadState::Retrying: return "retrying";
    case ReloadState::GivenUp: return "givenup";
    }
    return "?";
}

const char* outcomeName(ReloadOutcome o) {
    switch (o) {
    case ReloadOutcome::Loaded: return "loaded";
    case ReloadOutcome::Incompatible: return "incompatible";
    case ReloadOutcome::Failed: return "failed";
    }
    return "?";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: reload_walk <seed> <steps> <out.tla> [--faulty-seen]\n");
        return 2;
    }
    char* end = nullptr;
    const auto seed = std::strtoull(argv[1], &end, 10);
    if (*end != 0) return 2;
    const auto steps = std::strtoull(argv[2], &end, 10);
    if (*end != 0 || steps == 0) return 2;
    bool faulty = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-seen") == 0) faulty = true;
        else {
            std::fprintf(stderr, "reload_walk: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    Rng rng{seed};
    ReloadAttempts attempts(revisionText(0));
    int installedRev = 0;
    std::uint64_t installedMarker = 0, installs = 0, now = 0;
    // The revision the walk last tried, by number, as the model names it.
    int triedRev = 0;
    std::vector<std::string> records;
    auto record = [&](const char* op, const char* outcome) {
        records.push_back(std::string("[op |-> \"") + op + "\", outcome |-> \"" + outcome + "\", irev |-> " +
            std::to_string(installedRev) + ", imarker |-> " + std::to_string(installedMarker) + ", rev |-> " +
            std::to_string(triedRev) + ", marker |-> " + std::to_string(attempts.marker()) + ", st |-> \"" +
            stateName(attempts.state()) + "\", attempts |-> " + std::to_string(attempts.attempts()) + "]");
    };
    record("init", "");
    std::size_t retried = 0, givenUp = 0, skipped = 0;
    while (records.size() <= steps) {
        now += rng.below(3000);
        if (attempts.state() == ReloadState::Trying) {
            const auto pick = rng.below(8);
            const ReloadOutcome o = pick < 5 ? ReloadOutcome::Failed : pick < 7 ? ReloadOutcome::Loaded
                                                                                 : ReloadOutcome::Incompatible;
            if (faulty && o == ReloadOutcome::Failed) {
                // As before: the install was marked seen first, so a failure is final.
                attempts.ended(ReloadOutcome::Incompatible, now);
            } else {
                attempts.ended(o, now);
            }
            givenUp += attempts.state() == ReloadState::GivenUp;
            record("end", outcomeName(o));
            continue;
        }
        if (rng.below(6) == 0) {
            installedRev = static_cast<int>(rng.below(3));
            installedMarker = ++installs;
            record("install", "");
            continue;
        }
        const bool retry = attempts.state() == ReloadState::Retrying;
        if (attempts.due(revisionText(installedRev), installedMarker, now)) {
            retried += retry && attempts.attempts() > 1;
            triedRev = installedRev;
            record("try", "");
        } else {
            ++skipped;
            record("skip", "");
        }
    }
    std::ofstream out(argv[3]);
    out << "---- MODULE ReloadRetryTraceData ----\nEXTENDS Sequences\nTrace == <<\n";
    for (std::size_t i = 0; i < records.size(); ++i) out << "    " << records[i] << (i + 1 < records.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    out.close();
    if (!out) {
        std::fprintf(stderr, "reload_walk: writing %s failed\n", argv[3]);
        return 1;
    }
    // A walk that never retried, never gave up and never found a check not due checks too little.
    if (!faulty && (retried == 0 || givenUp == 0 || skipped == 0)) {
        std::fprintf(stderr, "reload_walk: seed %llu reached too little (retried %zu, given up %zu, skipped %zu): use "
            "more steps\n", static_cast<unsigned long long>(seed), retried, givenUp, skipped);
        return 1;
    }
    std::printf("reload_walk: %zu steps; retried %zu, given up %zu, skipped %zu\n", records.size() - 1, retried,
        givenUp, skipped);
    return 0;
}
