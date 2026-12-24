// Unified Nexus v2 application.dylib (macOS) / application.so (Linux) C ABI entry module.
#include "app/engine/engine.h"
#include "app/engine/url_opener.h"
#include "app/runtime/abi.h"

#include <atomic>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>

#if defined(NEXUS_TERMINAL_MODULE)
#include "app/terminals/vterm/vterm_module.h"
#endif

#if defined(NEXUS_WINDOW_MODULE)
#include "app/engine/window_module.h"
#include "window_module_sha256.h"

#include <cstdio>
#include <dlfcn.h>
#endif

extern "C" {

NEXUS_APP_EXPORT const NexusAppManifest* nexus_app_manifest(void) {
    return nexus::app::engine::unified_engine_manifest();
}

NEXUS_APP_EXPORT int nexus_app_run_server(NexusAppRunOptions* options) {
    nexus::app::engine::EngineConfig cfg;
#if defined(NEXUS_TERMINAL_MODULE)
    cfg.terminal_screens = nexus::app::terminals::vterm_screens();
#endif
    return nexus::app::engine::run_unified_l6_side(nexus::core::interface::Side::server, options, cfg);
}

NEXUS_APP_EXPORT int nexus_app_run_window(NexusAppRunOptions* options) {
    nexus::app::engine::EngineConfig cfg;
    if (const char* configured = std::getenv("NEXUS_ENGINE_STATE_DIR")) cfg.state_dir = configured;
    // The window role alone has an audio device, for its sounds; none under NEXUS_SILENT=1.
    cfg.window_sound_output =
        nexus::app::window_audio::systemUiAudio(std::getenv(nexus::app::window_audio::kUiAudioSilentVariable));
    // Links open in the system's browser: it lives as long as the window's run below.
    // Shared, for a browser's call that outlives the opener.
    const auto not_opened = std::make_shared<std::atomic<bool>>(false);
    nexus::app::engine::UrlOpener opener([not_opened, browser = nexus::app::engine::system_browser()](
                                             const std::string& url, const std::function<bool()>& stopping) {
        const bool opened = browser(url, stopping);
        if (!opened && !stopping()) *not_opened = true;
        return opened;
    });
    cfg.open_url = [&opener](const std::string& url) { return opener.open(url); };
    cfg.url_not_opened = [not_opened] { return not_opened->exchange(false); };
    cfg.window_comfort = nexus::app::engine::system_window_comfort;
#if defined(NEXUS_WINDOW_MODULE)
    // The window role draws with the Prax window (roadmap row 4.3), from the window module beside this one (in an
    // install, apps/<build id>/, where core placed both from its signed package): loaded here, by the window role
    // alone, and only if its bytes are the ones this build made (app/engine/window_module.h).
    Dl_info self{};
    if (dladdr(reinterpret_cast<void*>(&nexus_app_run_window), &self) != 0 && self.dli_fname != nullptr) {
        std::string dir = self.dli_fname;
        const auto slash = dir.find_last_of('/');
        dir = slash == std::string::npos ? std::string(".") : dir.substr(0, slash);
        std::string error;
        cfg.window_painter = nexus::app::engine::load_window_module(dir + "/" NEXUS_WINDOW_MODULE_FILE,
                                                                    NEXUS_WINDOW_MODULE_SHA256, error);
        if (!cfg.window_painter) {
            std::fprintf(stderr, "nexus window: drawing without the Prax window: %s\n", error.c_str());
        } else {
            std::fprintf(stderr, "nexus window: the Prax window module loaded from %s/%s\n", dir.c_str(),
                         NEXUS_WINDOW_MODULE_FILE);
        }
    }
#endif
    return nexus::app::engine::run_unified_l6_side(nexus::core::interface::Side::window, options, cfg);
}

}  // extern "C"
