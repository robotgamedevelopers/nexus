// The Prax window tracer's module entry (THROWAWAY; see NOTES.md): the three ABI symbols v2's loader resolves
// (app/runtime/abi.h, app/runtime/loader.cpp). Only the window side runs here: the server child keeps application.dylib.

#include "../../app/runtime/abi.h"

#include <cstdio>

#include "v2_side.h"

extern "C" {

NEXUS_APP_EXPORT const NexusAppManifest* nexus_app_manifest(void) {
    return static_cast<const NexusAppManifest*>(tracer::tracerManifest());
}

NEXUS_APP_EXPORT int nexus_app_run_server(NexusAppRunOptions* options) {
    if (options != nullptr)
        std::snprintf(options->error_buf, sizeof options->error_buf,
                      "the Prax window tracer is a window module: give it as --window-dylib, never as --dylib");
    return 2;   // core::platform::Code::invalid
}

NEXUS_APP_EXPORT int nexus_app_run_window(NexusAppRunOptions* options) {
    return tracer::tracerRunWindow(options, &tracer::makePraxWindow);
}

} // extern "C"
