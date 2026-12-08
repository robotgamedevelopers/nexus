// Clean modular runtime entry points for libnexus_application.{dylib,so} implementing:
//   - Core Interface v1 A1 AppHost (`app server` + `app window`)
//   - A11 WindowShell + ui_kit Starlark S1/S3/S9 view rendering -> BGRA8 IOSurface/shm
//   - OverlayController (Cmd+` zoom/fade, Escape, Cmd+Q/Tab, Quicksilver LauncherWatch, Rescue guard)
//   - AppWindowBridgeHandover preserve across live application.dylib swaps
#pragma once

#include "app/application/application_abi.h"
#include "app/runtime/abi.h"

namespace nexus::app::application {

struct BridgeBuildVariant {
    const char* version = "2.0.0";
    const char* build_tag = "v2.0.0-bridge";
    std::uint32_t accent_rgba = 0x58A6FFFFu;
    bool crash_probation = false;
};

const NexusAppManifest* bridge_manifest(const BridgeBuildVariant& variant, NexusAppManifest& storage);
int bridge_run_server(NexusAppRunOptions* options, const BridgeBuildVariant& variant);
int bridge_run_window(NexusAppRunOptions* options, const BridgeBuildVariant& variant);
const NexusApplicationApiV2* bridge_api_v2(const BridgeBuildVariant& variant);
int bridge_probation_health(int in_probation, const BridgeBuildVariant& variant);

} // namespace nexus::app::application
