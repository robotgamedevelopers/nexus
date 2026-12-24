// Drives the real sign-in notices (app/signin/sign_in_notices.h: progress, outcome, end, personActed, sweep and clear, as
// src/frame_host.cpp writes them where a sign-in or switch step answers, ends one on the person's key in its tab and
// sweeps them each frame) with a seeded random walk and writes the trace as a TLA+ module (SignInNoticeTraceData.tla)
// for models/SignInNoticeTrace.tla, under which TLC checks that the trace is a behaviour of models/SignInNotice.tla.
//
//   sign_in_notice_walk <seed> <steps> <out.tla> [--faulty-stuck]
//
// The walk is a pure function of its arguments: its random numbers come from the seed (splitmix64); no clock. It plays
// everything around the code: a sign-in or switch starting, a step saying where it is or what happened, a flow ending
// (with an outcome, with its notice ended, or with no word), the person's key in a session's tab, and the link lost.
// Each record is the state after one step: each session's flow running and whether the person has acted since its
// notice was written (the world's), and its notice's kind (the code's).
//
// --faulty-stuck plays main before 2026-12-01: a key ends nothing and no frame sweeps. TLC must reject it; that is the
// negative check that shows the binding can fail.

#include "sign_in_notices.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::signin;

struct Rng {
    std::uint64_t state;
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    std::size_t below(std::size_t n) { return std::size_t(next() % n); }
};

constexpr std::uint64_t kSessions = 3;   // sessions 1..3

} // namespace

int main(int argc, char** argv) {
    bool faulty = false;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-stuck") == 0) faulty = true;
        else args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: sign_in_notice_walk <seed> <steps> <out.tla> [--faulty-stuck]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(args[0], nullptr, 10);
    const long steps = std::strtol(args[1], nullptr, 10);
    if (steps < 1) {
        std::fprintf(stderr, "sign_in_notice_walk: steps must be at least 1\n");
        return 2;
    }
    Rng rng{seed};
    SignInNotices notices;
    bool running[kSessions + 1] = {};
    bool acted[kSessions + 1] = {};
    const auto sweep = [&] {
        if (!faulty) notices.sweep([&](std::uint64_t s) { return running[s]; });
    };
    const auto kind = [&](std::uint64_t s) {
        const auto* n = notices.find(s);
        return !n ? "\"none\"" : n->kind == SignInNoticeKind::Progress ? "\"progress\"" : "\"outcome\"";
    };
    const auto fn = [&](const auto& value) {
        std::ostringstream o;
        o << "(";
        for (std::uint64_t s = 1; s <= kSessions; ++s) o << (s > 1 ? " @@ " : "") << s << " :> " << value(s);
        o << ")";
        return o.str();
    };
    const auto record = [&] {
        std::ostringstream o;
        o << "[notice |-> " << fn(kind)
          << ", running |-> " << fn([&](std::uint64_t s) { return running[s] ? "TRUE" : "FALSE"; })
          << ", acted |-> " << fn([&](std::uint64_t s) { return acted[s] ? "TRUE" : "FALSE"; }) << "]";
        return o.str();
    };
    std::vector<std::string> trace{record()};
    int acts = 0, endedByAct = 0, swept = 0, losses = 0;
    for (long k = 0; k < steps; ++k) {
        const std::uint64_t s = 1 + rng.below(kSessions);
        switch (rng.below(12)) {
            case 0:
            case 1:     // a sign-in or switch starts and says so
                running[s] = true;
                notices.progress(s, "Signing in to Second…");
                acted[s] = false;
                break;
            case 2:     // a step of a running flow says where it is
                if (!running[s]) break;
                notices.progress(s, "Waiting for the server to open sign-in…");
                acted[s] = false;
                break;
            case 3:
            case 4:     // a step answers with what happened, or why nothing did
                notices.outcome(s, "Finish the pending account sign-in first.");
                acted[s] = false;
                break;
            case 5:
            case 6: {   // the flow ends: an outcome, the notice ended, or no word; the frame sweeps
                if (!running[s]) break;
                running[s] = false;
                const auto how = rng.below(3);
                if (how == 0) {
                    notices.outcome(s, "The sign-in to Second did not finish. Retry /account for this account.");
                    acted[s] = false;
                } else if (how == 1) {
                    notices.end(s);
                    acted[s] = false;
                } else {
                    swept += notices.find(s) && notices.find(s)->kind == SignInNoticeKind::Progress;
                }
                sweep();
                break;
            }
            case 7:
            case 8:
            case 9:
            case 10:    // the person's key in the session's tab
                endedByAct += notices.find(s) != nullptr;
                if (!faulty) notices.personActed(s);
                acted[s] = true;
                ++acts;
                break;
            default:    // the link is lost, now and then
                if (rng.below(8) != 0) break;
                notices.clear();
                for (auto& r : running) r = false;
                for (auto& a : acted) a = false;
                ++losses;
                break;
        }
        trace.push_back(record());
    }
    std::ofstream out(args[2]);
    if (!out) {
        std::fprintf(stderr, "sign_in_notice_walk: cannot write %s\n", args[2]);
        return 2;
    }
    out << "---- MODULE SignInNoticeTraceData ----\n";
    out << "\\* Written by app/signin/tests/sign_in_notice_walk: seed " << seed << ", " << steps << " steps"
        << (faulty ? ", faulty-stuck" : "") << ".\n";
    out << "EXTENDS TLC\nTrace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    out << ">>\n====\n";
    std::printf("sign_in_notice_walk: records %zu, %d keys (%d ending a notice), %d progress notices swept, %d links "
        "lost\n", trace.size(), acts, endedByAct, swept, losses);
    // A walk that never ends a notice by a key, or never sweeps one, checks too little.
    if (endedByAct == 0 || swept == 0) {
        std::fprintf(stderr, "sign_in_notice_walk: too few steps to end a notice by a key and by its flow\n");
        return 1;
    }
    return 0;
}
