#include "platform/platform.h"
int planted_switch_enum_fn(nexus::core::platform::Code c) {
    switch (c) {
        case nexus::core::platform::Code::ok: return 0;
        default: return 1;
    }
}
