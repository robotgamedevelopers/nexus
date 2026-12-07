#include "types.h"
int bus_planted_switch_enum_fn(nexus::app::bus::MessageStage s) {
    switch (s) {
        case nexus::app::bus::MessageStage::Queued: return 0;
        default: return 1;
    }
}
