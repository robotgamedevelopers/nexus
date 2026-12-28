// See launch_mode.h.

#include "launch_mode.h"

namespace nexus {

namespace {
bool gHasWindow = false;
UiLayerCall gUiLayer = nullptr;
} // namespace

UiLayerCall programUiLayer() {
    return gUiLayer;
}

void setProgramUiLayer(UiLayerCall call) {
    gUiLayer = call;
}

bool programHasWindow() {
    return gHasWindow;
}

void setProgramHasWindow(bool has) {
    gHasWindow = has;
}

std::string_view programName(std::string_view argv0) {
#if defined(_WIN32)
    const std::size_t slash = argv0.find_last_of("/\\");
#else
    const std::size_t slash = argv0.rfind('/');
#endif
    std::string_view name = slash == std::string_view::npos ? argv0 : argv0.substr(slash + 1);
#if defined(_WIN32)
    if (name.size() > 4 && (name.substr(name.size() - 4) == ".exe" || name.substr(name.size() - 4) == ".EXE")) {
        name.remove_suffix(4);
    }
#endif
    return name;
}

Launch launchModeOf(std::string_view argv0, std::string_view argv1) {
    const std::string_view name = programName(argv0);
    if (name == kServerName) {
        return {LaunchMode::Server, 0};
    }
    if (name == kSigninOpenName) {
        return {LaunchMode::SigninOpen, 0};
    }
    for (const char* browser : kBrowserNames) {
        if (name == browser) {
            return {LaunchMode::SigninOpen, 0};
        }
    }
    if (name == kLinkRelayName) {
        return {LaunchMode::LinkRelay, 0};
    }
    if (argv1 == kServerModeWord) {
        return {LaunchMode::Server, 1};
    }
    return {LaunchMode::Client, 0};
}

char** modeArguments(const Launch& launch, int argc, char** argv, int* count) {
    if (launch.skip != 1 || argc < 2) {
        *count = argc;
        return argv;
    }
    argv[1] = argv[0];
    *count = argc - 1;
    return argv + 1;
}

bool isVersionRequest(const Launch& launch, int argc, char** argv) {
    if (launch.mode != LaunchMode::Client && launch.mode != LaunchMode::Server) return false;
    if (argc != 2 || argv[1] == nullptr) return false;
    const std::string_view arg = argv[1];
    return arg == "--version" || arg == "-V";
}

} // namespace nexus
