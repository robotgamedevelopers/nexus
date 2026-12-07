#include "../handover.h"

int check_phase(nexus::app::migration::HandoverPhase p) {
    switch (p) {
        case nexus::app::migration::HandoverPhase::V1Running:
            return 0;
        case nexus::app::migration::HandoverPhase::V2Committed:
            return 1;
        default:
            return 2;
    }
}
