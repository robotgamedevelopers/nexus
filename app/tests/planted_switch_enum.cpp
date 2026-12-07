#include "app/runtime/runtime.h"
int app_planted_switch_enum_fn(nexus::app::runtime::AppPhase p) {
    switch (p) {
        case nexus::app::runtime::AppPhase::awaiting_hello: return 0;
        default: return 1;
    }
}
