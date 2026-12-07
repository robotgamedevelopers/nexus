#include "app/runtime/runtime.h"
int app_planted_nodiscard_fn() {
    nexus::core::platform::durable_make_directory("x");
    return 0;
}
