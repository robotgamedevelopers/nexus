// The Windows notification's bookkeeping (src/notice_tray.h) driven through a seeded walk: posts, withdrawals (of
// sessions with a notice and without), balloon and icon clicks and the shell's timeouts over three sessions, with a
// stand-in shell applying each Change as platform_win.cpp does; each step recorded for NoticeTrayTrace.tla, which
// checks it against NoticeTray.tla. No time, no sockets, no files but the trace.
//
//   notice_tray_walk <seed> <steps> <out.tla> [--faulty-stale | --faulty-keepicon]

#include "notice_tray.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: notice_tray_walk <seed> <steps> <out.tla> [--faulty-stale | --faulty-keepicon]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<unsigned>(std::stoul(argv[1])));
    const int steps = std::stoi(argv[2]);
    std::ofstream out(argv[3]);
    nexus::NoticeTray tray;
    for (int i = 4; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--faulty-stale")) tray.faultKeepBalloon = true;
        else if (!std::strcmp(argv[i], "--faulty-keepicon")) tray.faultKeepIcon = true;
        else return 2;
    }
    // The stand-in shell: what the Changes told it.
    bool icon = false;
    std::uint64_t shown = 0;
    const auto apply = [&](const nexus::NoticeTray::Change& c) {
        if (c.addIcon) icon = true;
        if (c.showBalloon) shown = c.session;
        if (c.clearBalloon) shown = 0;
        if (c.removeIcon) {
            icon = false;
            shown = 0;
        }
    };
    out << "---- MODULE NoticeTrayTraceData ----\nTrace == <<\n";
    bool first = true;
    const auto record = [&](const char* op, std::uint64_t s, std::uint64_t got) {
        out << (first ? "" : ",\n") << "[op |-> \"" << op << "\", s |-> " << s << ", got |-> " << got << ", out |-> <<";
        bool firstOut = true;
        for (const std::uint64_t each : tray.outstanding()) {
            out << (firstOut ? "" : ", ") << each;
            firstOut = false;
        }
        out << ">>, balloon |-> " << shown << ", icon |-> " << (icon ? "TRUE" : "FALSE") << "]";
        first = false;
    };
    record("init", 0, 0);
    std::uniform_int_distribution<std::uint64_t> session(1, 3);
    for (int step = 0; step < steps; ++step) {
        const int pick = std::uniform_int_distribution<int>(0, 9)(rng);
        if (pick < 4) {
            const std::uint64_t s = session(rng);
            apply(tray.post(s));
            record("post", s, 0);
        } else if (pick < 7) {
            const std::uint64_t s = session(rng);
            apply(tray.withdraw(s));
            record("withdraw", s, 0);
        } else if (pick < 8) {
            const std::uint64_t got = tray.balloonClicked();
            shown = 0;   // a clicked balloon leaves the screen
            record("click", 0, got);
        } else if (pick < 9) {
            record("iconclick", 0, tray.iconClicked());
        } else {
            tray.balloonGone();
            shown = 0;
            record("gone", 0, 0);
        }
    }
    out << "\n>>\n====\n";
    return out ? 0 : 1;
}
