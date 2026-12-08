// Planted dynamic test modules exercising AppModule compatibility refusals and rollback rules.
#include "app/runtime/abi.h"
#include "core/interface/interface.h"

#ifndef MOCK_KIND_BAD_MAJOR
#  define MOCK_KIND_BAD_MAJOR 0
#endif
#ifndef MOCK_KIND_NEWER_MINOR
#  define MOCK_KIND_NEWER_MINOR 0
#endif
#ifndef MOCK_KIND_BAD_ABI
#  define MOCK_KIND_BAD_ABI 0
#endif
#ifndef MOCK_KIND_BAD_SCHEMA
#  define MOCK_KIND_BAD_SCHEMA 0
#endif
#ifndef MOCK_KIND_MISSING_SYM
#  define MOCK_KIND_MISSING_SYM 0
#endif
#ifndef MOCK_KIND_V2_ADDITIVE
#  define MOCK_KIND_V2_ADDITIVE 0
#endif
#ifndef MOCK_KIND_V3_BREAKING
#  define MOCK_KIND_V3_BREAKING 0
#endif

extern "C" {

const NexusAppManifest* nexus_app_manifest(void) {
#if MOCK_KIND_V2_ADDITIVE
    static const uint32_t kV12[] = {1u, 2u};
    static const NexusAppManifest kM = {
        static_cast<uint32_t>(sizeof(NexusAppManifest)), NEXUS_APP_ABI_VERSION,
        nexus::core::interface::kInterfaceMajor, 0u, nexus::core::interface::kInterfaceMinor,
        nexus::core::interface::schema_build(), "2.0.0-additive", kV12, 2u, kV12, 2u, 2u};
#elif MOCK_KIND_V3_BREAKING
    static const uint32_t kV23[] = {2u, 3u};
    static const NexusAppManifest kM = {
        static_cast<uint32_t>(sizeof(NexusAppManifest)), NEXUS_APP_ABI_VERSION,
        nexus::core::interface::kInterfaceMajor, 0u, nexus::core::interface::kInterfaceMinor,
        nexus::core::interface::schema_build(), "3.0.0-breaking", kV23, 2u, kV23, 2u, 3u};
#elif MOCK_KIND_BAD_MAJOR
    static const uint32_t kV1[] = {1u};
    static const NexusAppManifest kM = {
        static_cast<uint32_t>(sizeof(NexusAppManifest)), NEXUS_APP_ABI_VERSION,
        99u, 0u, 0u, 0ull, "9.9.9-bad-major", kV1, 1u, kV1, 1u, 1u};
#elif MOCK_KIND_NEWER_MINOR
    static const uint32_t kV1[] = {1u};
    static const NexusAppManifest kM = {
        static_cast<uint32_t>(sizeof(NexusAppManifest)), NEXUS_APP_ABI_VERSION,
        nexus::core::interface::kInterfaceMajor, 99u, 99u, 0ull, "1.99.0-newer-minor", kV1, 1u, kV1, 1u, 1u};
#elif MOCK_KIND_BAD_ABI
    static const uint32_t kV1[] = {1u};
    static const NexusAppManifest kM = {
        static_cast<uint32_t>(sizeof(NexusAppManifest)), 99u,
        nexus::core::interface::kInterfaceMajor, 0u, nexus::core::interface::kInterfaceMinor,
        0ull, "1.0.0-bad-abi", kV1, 1u, kV1, 1u, 1u};
#elif MOCK_KIND_BAD_SCHEMA
    static const uint32_t kV1[] = {1u};
    static const NexusAppManifest kM = {
        static_cast<uint32_t>(sizeof(NexusAppManifest)), NEXUS_APP_ABI_VERSION,
        nexus::core::interface::kInterfaceMajor, 0u, nexus::core::interface::kInterfaceMinor,
        0xDEADBEEFULL, "1.0.0-bad-schema", kV1, 1u, kV1, 1u, 1u};
#else
    static const uint32_t kV1[] = {1u};
    static const NexusAppManifest kM = {
        static_cast<uint32_t>(sizeof(NexusAppManifest)), NEXUS_APP_ABI_VERSION,
        nexus::core::interface::kInterfaceMajor, 0u, nexus::core::interface::kInterfaceMinor,
        nexus::core::interface::schema_build(), "1.0.0-mock", kV1, 1u, kV1, 1u, 1u};
#endif
    return &kM;
}

#if !MOCK_KIND_MISSING_SYM
int nexus_app_run_server(NexusAppRunOptions* /*options*/) { return 0; }
int nexus_app_run_window(NexusAppRunOptions* /*options*/) { return 0; }
#endif

}  // extern "C"
