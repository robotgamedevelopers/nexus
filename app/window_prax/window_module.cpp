// application_window: the Prax window's own module (roadmap row 4.3). Only the window role loads it
// (engine/engine_entry.cpp nexus_app_run_window, after checking its SHA-256 against the one the application module was
// built with), so the server role, which loads the same application module, never maps Prax or its libraries.
#include "app/engine/window_painter.h"
#include "prax_painter.h"

#if defined(_WIN32)
#define NEXUS_WINDOW_MODULE_EXPORT __declspec(dllexport)
#else
#define NEXUS_WINDOW_MODULE_EXPORT __attribute__((visibility("default")))
#endif

extern "C" NEXUS_WINDOW_MODULE_EXPORT nexus::app::engine::WindowPainter* nexus_window_painter_create() {
    return nexus::app::window_prax::new_prax_painter();
}
