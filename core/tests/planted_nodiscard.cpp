#include "platform/platform.h"
int planted_nodiscard_fn() {
    nexus::core::platform::durable_make_directory("x");
    return 0;
}
