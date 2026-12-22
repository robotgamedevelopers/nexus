// Unified Nexus v2 application.dylib (macOS) / application.so (Linux) C ABI entry module.
#include "app/engine/engine.h"
#include "app/runtime/abi.h"

#include <cstdlib>

#if defined(NEXUS_WINDOW_PRAX)
#include "app/window_prax/prax_painter.h"
#endif

extern "C" {

NEXUS_APP_EXPORT const NexusAppManifest* nexus_app_manifest(void) {
    return nexus::app::engine::unified_engine_manifest();
}

NEXUS_APP_EXPORT int nexus_app_run_server(NexusAppRunOptions* options) {
    nexus::app::engine::EngineConfig cfg;
    return nexus::app::engine::run_unified_l6_side(nexus::core::interface::Side::server, options, cfg);
}

NEXUS_APP_EXPORT int nexus_app_run_window(NexusAppRunOptions* options) {
    nexus::app::engine::EngineConfig cfg;
    if (const char* configured = std::getenv("NEXUS_ENGINE_STATE_DIR")) cfg.state_dir = configured;
#if defined(NEXUS_WINDOW_PRAX)
    // The window child draws with the Prax window (roadmap row 4.3).
    cfg.window_painter = nexus::app::window_prax::make_prax_painter();
#endif
    return nexus::app::engine::run_unified_l6_side(nexus::core::interface::Side::window, options, cfg);
}

}  // extern "C"
