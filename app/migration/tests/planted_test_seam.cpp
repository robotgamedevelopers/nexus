// Planted (roadmap row 5.5): a target that is not a test target names a fault switch. Built against the shipped
// library (no NEXUS_MIGRATION_TEST_SEAM), handover_test_seam.h must refuse to compile.
#include "../handover_test_seam.h"

int main() {
    nexus::app::migration::HandoverTestFaults faults;
    return static_cast<int>(faults.crash_at);
}
