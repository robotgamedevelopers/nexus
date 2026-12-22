// The retired in-place cutover's test-only fault switches (roadmap row 5.5). They exist only in a test build: a
// target compiled with NEXUS_MIGRATION_TEST_SEAM=1 (app/migration/CMakeLists.txt gives it to the test libraries and
// to nothing that ships). The shipped library refuses them three ways: this header will not compile without the
// define, handover.cpp will not compile with it beside NEXUS_MIGRATION_SHIPPED, and the check test
// app_migration_no_test_seam_shipped finds no seam marker in the shipped library (and finds it in the test one).
#pragma once

#if !defined(NEXUS_MIGRATION_TEST_SEAM) || !NEXUS_MIGRATION_TEST_SEAM
#error "handover_test_seam.h is for test targets only: the shipped build carries no fault switch"
#endif

#include <cstdint>

namespace nexus::app::migration {

// Where a test makes the cutover stop as if the host had crashed there.
enum class CrashPoint : std::uint8_t {
    None = 0,
    AfterQuiesce = 1,
    AfterSnapshot = 2,
    MidImport = 3,  // after the third domain the staging code itself staged
    BeforeHealthProbe = 4,
};

// A deliberately broken cutover, for the trace walk's faulty runs: TLC must refuse each one's trace.
enum class TraceBug : std::uint8_t {
    None = 0,
    IncompleteImport = 1,  // the staging code stops after three domains and probation is entered anyway
    PromoteUnhealthy = 2,  // v2 is committed with its health probe failed
    SplitBrain = 3,
    EarlyUnitSwap = 4,  // probation is entered with the live units already handed to v2
};

struct HandoverTestFaults {
    CrashPoint crash_at = CrashPoint::None;
    TraceBug trace_bug = TraceBug::None;
    // v1's fallback is found unbootable from quiescence on (the step "v1_unbootable", right after "quiesce"): any
    // way the attempt then ends that would hand back to v1 ends in L9 Rescue instead.
    bool v1_unbootable = false;
    // Lets a DryRunServiceController (records, runs nothing) stand in for the live one.
    bool allow_dry_run_controller = false;
    // Skips the cutover C1 check that the v2 boot target is installed (fixtures with no boot tree).
    bool skip_v2_boot_target_check = false;
};

} // namespace nexus::app::migration
