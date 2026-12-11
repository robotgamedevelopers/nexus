#include "application_module.h"

#ifndef NEXUS_CANDIDATE_VERSION
#define NEXUS_CANDIDATE_VERSION "2.0.0"
#endif

#ifndef NEXUS_CANDIDATE_TAG
#define NEXUS_CANDIDATE_TAG "v2.0.0-bridge"
#endif

#ifndef NEXUS_CANDIDATE_ACCENT_RGBA
#define NEXUS_CANDIDATE_ACCENT_RGBA 0x58A6FFFFu
#endif

#ifndef NEXUS_CANDIDATE_CRASH_PROBATION
#define NEXUS_CANDIDATE_CRASH_PROBATION 0
#endif

namespace {

const nexus::app::application::BridgeBuildVariant& build_variant() noexcept {
    static const nexus::app::application::BridgeBuildVariant kVar{
        NEXUS_CANDIDATE_VERSION,
        NEXUS_CANDIDATE_TAG,
        static_cast<std::uint32_t>(NEXUS_CANDIDATE_ACCENT_RGBA),
        NEXUS_CANDIDATE_CRASH_PROBATION != 0,
    };
    return kVar;
}

} // namespace

extern "C" {

NEXUS_APP_EXPORT const NexusAppManifest* nexus_app_manifest(void) {
    static const NexusAppManifest kManifest = []() {
        NexusAppManifest m{};
        (void)nexus::app::application::bridge_manifest(build_variant(), m);
        return m;
    }();
    return &kManifest;
}

NEXUS_APP_EXPORT const NexusAppManifest* nexus_app_get_manifest(void) {
    return nexus_app_manifest();
}

NEXUS_APP_EXPORT int nexus_app_run_server(NexusAppRunOptions* options) {
    return nexus::app::application::bridge_run_server(options, build_variant());
}

NEXUS_APP_EXPORT int nexus_app_run_window(NexusAppRunOptions* options) {
    return nexus::app::application::bridge_run_window(options, build_variant());
}

NEXUS_APP_EXPORT const NexusApplicationApiV2* nexus_application_api_v2(void) {
    return nexus::app::application::bridge_api_v2(build_variant());
}

NEXUS_APP_EXPORT int nexus_cutover_probation_health(int in_probation) {
    return nexus::app::application::bridge_probation_health(in_probation, build_variant());
}

} // extern "C"
