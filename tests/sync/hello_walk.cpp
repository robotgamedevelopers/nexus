// Drives the real decision on two Hellos (src/sync/formats.h: refusalOfWindow, which nexus-server runs on the window's
// Hello; refusalOfServer, which the window runs on the server's; refusalIn, which reads the server's refusal out of
// nexus-server new's line as the window's bootstrap gets it; sideToUpdate and linkFormat) with a seeded random walk,
// and writes the trace as a TLA+ module (HelloTraceData.tla) for models/HelloTrace.tla, under which TLC checks that
// the trace is a behaviour of models/Hello.tla.
//
//   hello_walk <seed> <steps> <out.tla> [--faulty-floor | --faulty-side]
//
// The releases are this build's own Hellos (sync::kWindowHello, the window's; sync::kHello, the server's) after those
// of the builds before it as they were: format 3 (from before Hello: its format alone, statedFormat), 4, 5 and 6 from
// before Hello.schema (no build version, a window's floor still 1), each end working with every older one; this
// build's server refuses the windows of the first three (below kMinPeer). The walk deploys a release on either end
// or both, and the window asks; each record is the state after one step: the releases, and from the code the
// outcome, the end sideToUpdate names, the end the refusal's line names (the server's line through refusalIn when
// the server refused, the window's own otherwise), and the link's format. No clock, no process, no socket.
//
// --faulty-floor gives this build's window a floor of 1, as before t-wire-version;
// --faulty-side names the window where sideToUpdate names the server. TLC must reject both.

#include "sync/formats.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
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
};

struct Release {
    Hello window;
    Hello server;
};

const char* sideName(UpdateSide s) {
    switch (s) {
        case UpdateSide::None: return "none";
        case UpdateSide::Window: return "window";
        case UpdateSide::Server: return "server";
    }
    return "?";
}

// The end a refusal's line names, by its words (formats.cpp windowRefusal, serverRefusal).
const char* named(const std::string& line) {
    if (line.rfind("nexus-server is too old for this window", 0) == 0) return "server";
    if (line.rfind("This window is too old for nexus-server", 0) == 0) return "window";
    return "?";
}

struct State {
    std::size_t w = 1, s = 1;   // releases, from 1
    std::string outcome = "none", side = "none", said = "none";
    std::uint32_t format = 0;
};

} // namespace

int main(int argc, char** argv) {
    bool faultyFloor = false;
    bool faultySide = false;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-floor") == 0) {
            faultyFloor = true;
        } else if (std::strcmp(argv[i], "--faulty-side") == 0) {
            faultySide = true;
        } else {
            args.push_back(argv[i]);
        }
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: hello_walk <seed> <steps> <out.tla> [--faulty-floor | --faulty-side]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(args[0], nullptr, 10);
    const long steps = std::strtol(args[1], nullptr, 10);
    if (steps < 1) {
        std::fprintf(stderr, "hello_walk: steps must be at least 1\n");
        return 2;
    }
    Hello window = kWindowHello;
    if (faultyFloor) window.minPeer = 1;
    const std::vector<Release> releases = {
        {statedFormat(3), statedFormat(3)},
        {Hello{4, 1, 0}, Hello{4, 1, 0}},
        {Hello{5, 1, 0}, Hello{5, 1, 0}},
        {Hello{kActsFormat, 1, 0}, Hello{kActsFormat, 1, 0}},
        {window, kHello},
    };
    const std::size_t n = releases.size();

    Rng rng{seed};
    State st;
    st.w = 1 + rng.below(n);
    st.s = 1 + rng.below(n);
    const auto record = [&] {
        std::ostringstream o;
        o << "[w |-> " << st.w << ", s |-> " << st.s << ", outcome |-> \"" << st.outcome << "\", side |-> \""
          << st.side << "\", said |-> \"" << st.said << "\", format |-> " << st.format << "]";
        return o.str();
    };
    std::vector<std::string> trace{record()};
    int links = 0, refusals = 0, deploys = 0;
    for (long k = 0; k < steps; ++k) {
        if (st.outcome == "none" && rng.below(3) != 0) {
            // The window asks: nexus-server new hands the window's Hello to the server, which answers with its ERROR
            // line or its CONNECT line and Hello; the window reads either.
            const Hello& win = releases[st.w - 1].window;
            const Hello& srv = releases[st.s - 1].server;
            const std::string byServer = refusalOfWindow(win, srv);
            std::string line;
            if (!byServer.empty()) {
                line = refusalIn("`ssh host nexus-server new` exited 1 without a CONNECT line: nexus-server: " +
                    byServer);
            } else {
                line = refusalOfServer(srv, win);
            }
            if (line.empty()) {
                st.outcome = "linked";
                st.side = st.said = "none";
                st.format = linkFormat(win.proto, srv.proto);
                ++links;
            } else {
                UpdateSide side = sideToUpdate(win, srv);
                if (faultySide && side == UpdateSide::Server) side = UpdateSide::Window;
                st.outcome = "refused";
                st.side = sideName(side);
                st.said = named(line);
                st.format = 0;
                ++refusals;
            }
        } else {
            // The person installs another release on the window, the server or both.
            std::size_t w = st.w, s = st.s;
            while (w == st.w && s == st.s) {
                switch (rng.below(3)) {
                    case 0: w = 1 + rng.below(n); break;
                    case 1: s = 1 + rng.below(n); break;
                    default: w = 1 + rng.below(n); s = 1 + rng.below(n); break;
                }
            }
            st = State{};
            st.w = w;
            st.s = s;
            ++deploys;
        }
        trace.push_back(record());
    }
    std::ofstream out(args[2]);
    if (!out) {
        std::fprintf(stderr, "hello_walk: cannot write %s\n", args[2]);
        return 2;
    }
    out << "---- MODULE HelloTraceData ----\n";
    out << "\\* Written by tests/sync/hello_walk: seed " << seed << ", " << steps << " steps"
        << (faultyFloor ? ", faulty-floor" : "") << (faultySide ? ", faulty-side" : "") << ".\n";
    out << "EXTENDS Naturals, TLC\n";
    out << "TraceReleases == 1.." << n << "\n";
    const auto row = [&](const char* name, auto field) {
        out << name << " == <<";
        for (std::size_t i = 0; i < n; ++i) out << (i ? ", " : "") << field(releases[i]);
        out << ">>\n";
    };
    row("TraceProto", [](const Release& r) { return r.window.proto; });
    row("TraceWFloor", [](const Release& r) { return r.window.minPeer; });
    row("TraceSFloor", [](const Release& r) { return r.server.minPeer; });
    // The first format whose server carries out all this build's window sends: the law's floor for its window.
    out << "TraceActs == " << kActsFormat << "\n";
    out << "Trace == <<\n";
    for (std::size_t i = 0; i < trace.size(); ++i) {
        out << "  " << trace[i] << (i + 1 < trace.size() ? ",\n" : "\n");
    }
    out << ">>\n====\n";
    std::printf("hello_walk: %zu records, %d deploys, %d links, %d refusals\n", trace.size(), deploys, links,
        refusals);
    // A walk that never links, or never refuses, checks too little: say so loudly.
    if (links == 0 || (refusals == 0 && !faultyFloor)) {
        std::fprintf(stderr, "hello_walk: too few steps to both link and refuse\n");
        return 1;
    }
    return 0;
}
