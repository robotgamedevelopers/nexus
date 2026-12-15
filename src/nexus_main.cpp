// main() of the one program, nexus (docs/builds.md "One program"): the window by default, the server with the server
// word (`nexus server <verb> ...`) or under the name nexus-server, and the helpers the server and the link start under
// their names (launch_mode.h). On macOS it is the executable of Nexus.app, so every mode runs under the application's
// one signing identity, and a privacy grant made to Nexus.app covers the server and everything it starts.
//
// The mode is chosen before anything else runs: the server and the helpers never touch AppKit, so a server started by
// launchd or over ssh has no Dock icon, no menu bar and never takes the focus; only the window's main makes an
// application (src/platform_mac.mm).

#include <cstdio>
#include <string_view>

#include "launch_mode.h"
#include "program_modes.h"
#ifndef NEXUS_VERSION
#define NEXUS_VERSION "unknown"   // CMake's PROJECT_VERSION, the string the rest of nexus reports
#endif
#if NEXUS_HAS_CLIENT
#include "ui_layer.h"
#endif

int main(int argc, char** argv) {
    const std::string_view argv0 = argc > 0 && argv[0] != nullptr ? argv[0] : "";
    const std::string_view argv1 = argc > 1 && argv[1] != nullptr ? argv[1] : "";
    const nexus::Launch launch = nexus::launchModeOf(argv0, argv1);
    nexus::setProgramHasWindow(NEXUS_HAS_CLIENT != 0);
#if NEXUS_HAS_CLIENT
    // The server of a program with the window answers nexus_ui on this machine's layer (server/ui_call.h).
    nexus::setProgramUiLayer(&nexus::uiLayerCall);
#endif
    int n = argc;
    char** args = nexus::modeArguments(launch, argc, argv, &n);
    // `nexus --version` (and -V): the version, exit 0, before a window, a display, a lock or any state is touched.
    if (nexus::isVersionRequest(launch, n, args)) {
        std::printf("nexus %s\n", NEXUS_VERSION);
        return 0;
    }
    switch (launch.mode) {
    case nexus::LaunchMode::Server:
#if NEXUS_HAS_SERVER
        return nexusServerMain(n, args);
#else
        std::fprintf(stderr, "nexus: this build has no server mode (on Windows the server runs inside WSL2: "
                             "docs/README.md)\n");
        return 2;
#endif
    case nexus::LaunchMode::SigninOpen:
#if NEXUS_HAS_SERVER
        return nexusSigninOpenMain(n, args);
#else
        return 1;
#endif
    case nexus::LaunchMode::LinkRelay:
#if NEXUS_HAS_RELAY
        return nexusLinkRelayMain(n, args);
#else
        std::fprintf(stderr, "nexus: this build has no nexus-link-relay (it is the Linux build's, inside WSL2)\n");
        return 2;
#endif
    case nexus::LaunchMode::Client:
        break;
    }
#if NEXUS_HAS_CLIENT
    return nexusClientMain(n, args);
#else
    std::fprintf(stderr, "nexus: this build has no window (Prax has no window backend here); it runs the server: "
                         "nexus server <verb> ... (`nexus server` lists the verbs)\n");
    return 2;
#endif
}
