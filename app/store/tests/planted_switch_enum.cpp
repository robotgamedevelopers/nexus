#include "status.h"
int store_planted_switch_enum_fn(nexus::app::store::Status::Code c) {
    switch (c) {
        case nexus::app::store::Status::Code::Ok: return 0;
        default: return 1;
    }
}
