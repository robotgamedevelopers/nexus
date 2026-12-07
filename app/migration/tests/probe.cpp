#include "../handover.h"

int main() {
    nexus::app::migration::HandoverEngine engine;
    return engine.phase() == nexus::app::migration::HandoverPhase::V1Running ? 0 : 1;
}
