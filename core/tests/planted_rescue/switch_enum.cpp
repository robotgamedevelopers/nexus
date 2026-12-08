#include "rescue/rescue.h"
int check_state(nexus::core::rescue::VtState s) {
    switch (s) {
    case nexus::core::rescue::VtState::ground:
        return 1;
    default:
        return 0;
    }
}
