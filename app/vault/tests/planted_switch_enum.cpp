#include "nexus/vault/types.h"
int vault_planted_switch_enum_fn(nexus::app::vault::ErrorCode c) {
    switch (c) {
        case nexus::app::vault::ErrorCode::ok: return 0;
        default: return 1;
    }
}
