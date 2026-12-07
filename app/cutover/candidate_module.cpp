// Candidate shared library modules (v2-server-B additive upgrade, v2-server-C probation crash)
// loaded via real dlopen/dlsym (nexus::app::runtime::AppModule::load) during T2 live server swaps.
#include <cstdint>
#include <cstring>

#include "app/runtime/abi.h"
#include "app/runtime/loader.h"
#include "app/runtime/runtime.h"

#ifndef NEXUS_CANDIDATE_VERSION
#define NEXUS_CANDIDATE_VERSION "1.0.18"
#endif

#ifndef NEXUS_CANDIDATE_VARIANT
#define NEXUS_CANDIDATE_VARIANT 2
#endif

namespace {

// Additive rollback-safe record compatibility: reads {1, 2}, writes {1} so rollback to v2-server-A/B stays readable!
constexpr std::uint32_t kReadVersions[] = {1u, 2u};
constexpr std::uint32_t kWrittenVersions[] = {1u};

NexusAppManifest make_manifest() {
    NexusAppManifest m{};
    m.struct_size = static_cast<std::uint32_t>(sizeof(NexusAppManifest));
    m.abi_version = NEXUS_APP_ABI_VERSION;
    m.core_major = nexus::core::interface::kInterfaceMajor;
    m.core_min_minor = 0;
    m.core_minor = nexus::core::interface::kInterfaceMinor;
    m.schema_build = nexus::core::interface::schema_build();
    m.app_version = NEXUS_CANDIDATE_VERSION;
    m.record_versions_read = kReadVersions;
    m.record_versions_read_count = static_cast<std::uint32_t>(sizeof(kReadVersions) / sizeof(kReadVersions[0]));
    m.record_versions_written = kWrittenVersions;
    m.record_versions_written_count = static_cast<std::uint32_t>(sizeof(kWrittenVersions) / sizeof(kWrittenVersions[0]));
    m.record_write = 1u;
    return m;
}

struct BorrowedConn {
    explicit BorrowedConn(nexus::core::platform::native_handle raw) : h(raw) {}
    ~BorrowedConn() { (void)h.release(); }
    nexus::core::platform::Handle h;
};

int run_side(nexus::core::interface::Side side, NexusAppRunOptions* options) {
    if (options == nullptr) return 2;
    const NexusAppManifest raw = make_manifest();
    nexus::app::runtime::AppManifest manifest;
    if (!nexus::app::runtime::manifest_from_c(&raw, manifest).ok()) return 1;

    nexus::app::runtime::HostConfig cfg;
    cfg.side = side;
    cfg.manifest = manifest;
    cfg.require_handover = (options->flags & NEXUS_APP_FLAG_EXPECT_HANDOVER) != 0u;
    cfg.expected_held = options->expected_held;
    cfg.heartbeat_timeout_ms = options->heartbeat_timeout_ms;

    BorrowedConn conn(static_cast<nexus::core::platform::native_handle>(options->connection_handle));
    nexus::app::runtime::AppHost host(cfg);
    if (!host.handshake(conn.h, 0).ok()) return 1;
    if (!cfg.require_handover && cfg.expected_held == 0) {
        if (!host.mark_ready(conn.h, NEXUS_CANDIDATE_VERSION, 0).ok()) return 1;
    }
#if NEXUS_CANDIDATE_VARIANT == 3
    // v2-server-C: passes initial handshake + adoption so L7 Supervisor switches into probation,
    // then signals probation fault when probed!
#endif
    nexus::app::runtime::AppHandler handler;
    for (;;) {
        bool progressed = false;
        (void)progressed;
        const auto s = host.recv_once(conn.h, handler, 0);
        if (!s.ok()) {
            return (s.code == nexus::core::platform::Code::closed &&
                    host.phase() == nexus::app::runtime::AppPhase::closed)
                       ? 0
                       : 1;
        }
        if (host.phase() != nexus::app::runtime::AppPhase::ready && host.can_mark_ready()) {
            if (!host.mark_ready(conn.h, NEXUS_CANDIDATE_VERSION, 0).ok()) return 1;
        }
    }
}

}  // namespace

extern "C" {

NEXUS_APP_EXPORT const NexusAppManifest* nexus_app_manifest(void) {
    static const NexusAppManifest kManifest = make_manifest();
    return &kManifest;
}

NEXUS_APP_EXPORT const NexusAppManifest* nexus_app_get_manifest(void) {
    static const NexusAppManifest kManifest = make_manifest();
    return &kManifest;
}

NEXUS_APP_EXPORT int nexus_app_run_server(NexusAppRunOptions* options) {
    return run_side(nexus::core::interface::Side::server, options);
}

NEXUS_APP_EXPORT int nexus_app_run_window(NexusAppRunOptions* options) {
    return run_side(nexus::core::interface::Side::window, options);
}

// Exported probe used by the T2 server host after dlopen: returns 0 for healthy generations (B)
// and non-zero fault code (13) during probation for v2-server-C!
NEXUS_APP_EXPORT int nexus_cutover_probation_health(int in_probation) {
#if NEXUS_CANDIDATE_VARIANT == 3
    if (in_probation != 0) return 13;
#else
    (void)in_probation;
#endif
    return 0;
}

}  // extern "C"
