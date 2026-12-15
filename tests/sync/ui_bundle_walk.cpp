// Drives the real decisions on the client UI bundle (src/sync/ui_bundle.h: UiBundleLink::carries, which the server's
// stateOf runs for each link; UiBundleWindow::connected, got and checked, which the window's ServerBundles runs) with a
// seeded random walk, and writes the trace as a TLA+ module (UiBundleTraceData.tla) for models/UiBundleTrace.tla,
// under which TLC checks that the trace is a behaviour of models/UiBundle.tla.
//
//   ui_bundle_walk <seed> <steps> <out.tla> [--faulty-unsticky]
//
// Two windows and three bundles, as MCUiBundle: w1 takes every bundle, w2's validator refuses bundle 3. The server's
// build (sends) and each window's (takes) are drawn at the start. Each step is one of the model's actions: a window
// links (its Hello says its file's stamp; the server makes the link's UiBundleLink), a link ends, a deploy changes the
// server's bundle (each link asked whether it carries it), the person changes a window's file, or a window takes in
// what its link carries (got, then checked with the validity table's verdict, and its file written when taken). Each
// record is the state after the step; base and refused are read from the window's UiBundleWindow, and carry from the
// link's UiBundleLink. No clock, no file, no socket.
//
// --faulty-unsticky gives the server a link that carries the bundle only while the stamps differ (sent cleared before
// each question). TLC must reject it.

#include "sync/ui_bundle.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::sync;

struct Rng {
    std::uint64_t state;
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    std::size_t below(std::size_t n) { return std::size_t(next() % n); }
    bool coin() { return (next() & 1) != 0; }
};

constexpr int kBundles = 3;
constexpr int kWindows = 2;

// A bundle's number as the code's stamp, and back (0: none).
std::string stampOf(int b) { return b == 0 ? std::string() : std::string(1, char('0' + b)); }
int numberOf(const std::string& s) { return s.empty() ? 0 : s[0] - '0'; }

// The validity table: w2 (index 1) is an older window whose validator refuses bundle 3.
bool valid(int w, int b) { return w == 0 || b != 3; }

struct Window {
    bool takes = false;
    bool conn = false;
    int local = 1;
    int hello = 1;
    bool edited = false;
    int inflight = 0;
    UiBundleWindow decision;
    std::optional<UiBundleLink> link;   // the server's, while linked
};

} // namespace

int main(int argc, char** argv) {
    bool unsticky = false;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-unsticky") == 0) {
            unsticky = true;
        } else {
            args.push_back(argv[i]);
        }
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: ui_bundle_walk <seed> <steps> <out.tla> [--faulty-unsticky]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(args[0], nullptr, 10);
    const long steps = std::strtol(args[1], nullptr, 10);
    if (steps < 1) {
        std::fprintf(stderr, "ui_bundle_walk: steps must be at least 1\n");
        return 2;
    }
    Rng rng{seed};
    int srv = 1 + int(rng.below(kBundles));
    // Most walks are of a server that sends and windows that take: that is where the decisions are.
    const bool sends = rng.below(5) != 0;
    std::array<Window, kWindows> ws;
    for (int w = 0; w < kWindows; ++w) {
        ws[w].takes = rng.below(4) != 0;
        ws[w].local = 1 + int(rng.below(kBundles));
        ws[w].hello = ws[w].local;
        ws[w].decision.connected(stampOf(ws[w].local));   // the model's Init: base = local
    }
    // Whether the server's link for window w carries bundle b now (server/server.cpp stateOf).
    const auto carries = [&](Window& x, int b) {
        if (!sends || !x.link) return false;
        if (unsticky) x.link->sent = false;
        return x.link->carries(stampOf(b));
    };

    const auto fn = [](const auto& field) {
        std::ostringstream o;
        o << "<<";
        for (int w = 0; w < kWindows; ++w) o << (w ? ", " : "") << field(w);
        o << ">>";
        return o.str();
    };
    const auto boolText = [](bool b) { return b ? "TRUE" : "FALSE"; };
    // No bundle is 0 (UiBundleTrace.tla's None): a number, so TLC compares it with the bundles.
    const auto bundleText = [](int b) { return std::to_string(b); };
    const auto record = [&] {
        std::ostringstream o;
        o << "[srv |-> " << srv << ", sends |-> " << boolText(sends)
          << ", takes |-> " << fn([&](int w) { return boolText(ws[w].takes); })
          << ", conn |-> " << fn([&](int w) { return boolText(ws[w].conn); })
          << ", local |-> " << fn([&](int w) { return std::to_string(ws[w].local); })
          << ", hello |-> " << fn([&](int w) { return std::to_string(ws[w].hello); })
          << ", base |-> " << fn([&](int w) { return std::to_string(numberOf(ws[w].decision.base())); })
          << ", refused |-> " << fn([&](int w) { return bundleText(numberOf(ws[w].decision.refused())); })
          << ", carry |-> " << fn([&](int w) { return boolText(ws[w].link && ws[w].link->sent); })
          << ", inflight |-> " << fn([&](int w) { return bundleText(ws[w].inflight); })
          << ", edited |-> " << fn([&](int w) { return boolText(ws[w].edited); }) << "]";
        return o.str();
    };
    std::vector<std::string> trace{record()};
    int checks = 0, taken = 0, refusals = 0, kept = 0, deploys = 0;
    for (long k = 0; k < steps; ++k) {
        const int w = int(rng.below(kWindows));
        Window& x = ws[w];
        switch (rng.below(6)) {
            case 0:    // the window links, or its link ends
                if (!x.conn) {
                    x.conn = true;
                    x.hello = x.local;
                    x.decision.connected(stampOf(x.local));
                    x.edited = false;
                    x.link.reset();
                    if (sends) x.link = UiBundleLink{x.takes, stampOf(x.local), false};
                    x.inflight = carries(x, srv) ? srv : 0;
                } else {
                    x.conn = false;
                    x.link.reset();
                    x.inflight = 0;
                }
                break;
            case 1: {  // a deploy
                int b = srv;
                while (b == srv) b = 1 + int(rng.below(kBundles));
                srv = b;
                for (Window& y : ws) {
                    if (y.conn && carries(y, b)) y.inflight = b;
                }
                ++deploys;
                break;
            }
            case 2: {  // the person changes the window's file on its own machine
                int b = x.local;
                while (b == x.local) b = 1 + int(rng.below(kBundles));
                x.local = b;
                x.edited = x.conn;
                break;
            }
            default:   // the window takes in what its link carries
                if (!x.conn || x.inflight == 0) break;
                const int b = x.inflight;
                const auto step = x.decision.got(stampOf(b), stampOf(x.local));
                if (step == UiBundleWindow::Step::Check) {
                    ++checks;
                    const bool ok = valid(w, b);
                    x.decision.checked(stampOf(b), ok);
                    if (ok) {
                        x.local = b;
                        ++taken;
                    } else {
                        ++refusals;
                    }
                } else if (step == UiBundleWindow::Step::Kept) {
                    ++kept;
                }
                x.inflight = 0;
                break;
        }
        trace.push_back(record());
    }
    std::ofstream out(args[2]);
    if (!out) {
        std::fprintf(stderr, "ui_bundle_walk: cannot write %s\n", args[2]);
        return 2;
    }
    out << "---- MODULE UiBundleTraceData ----\n";
    out << "\\* Written by tests/sync/ui_bundle_walk: seed " << seed << ", " << steps << " steps"
        << (unsticky ? ", faulty-unsticky" : "") << ".\n";
    out << "EXTENDS Naturals, TLC\n";
    out << "Trace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) {
        out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    }
    out << ">>\n====\n";
    std::printf("ui_bundle_walk: %zu records, %d deploys, %d checks, %d taken, %d refused, %d kept\n", trace.size(),
        deploys, checks, taken, refusals, kept);
    // A walk that never takes a bundle checks too little: say so loudly.
    if (sends && taken == 0) {
        std::fprintf(stderr, "ui_bundle_walk: too few steps to take a bundle\n");
        return 1;
    }
    return 0;
}
