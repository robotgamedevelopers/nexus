// The launcher built with its faults (src/server/launcher.cpp fault(), NEXUS_LAUNCHER_FAULTS): `launcher_faults launch
// <command> ...`, where NEXUS_LAUNCHER_FAULT names the one fault this start takes. A test's alone, never shipped: the
// corpus's faults (tests/launcher/faults.json) run it, and the reference with tests/launcher/faults.py.
#include "server/launcher.h"

#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
    if (argc < 2 || std::strcmp(argv[1], "launch") != 0) {
        std::fprintf(stderr, "usage: launcher_faults launch <command> [<argument>...]\n");
        return 2;
    }
    return nexus::server::launchMain(argc, argv);
}
