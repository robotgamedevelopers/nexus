// nexus application, layer A1: dynamic module loader and manifest/record compatibility verifier.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "app/runtime/abi.h"
#include "core/interface/interface.h"
#include "core/platform/platform.h"

namespace nexus::app::runtime {

struct AppManifest {
    std::uint32_t abi_version = NEXUS_APP_ABI_VERSION;
    std::uint32_t core_major = core::interface::kInterfaceMajor;
    std::uint32_t core_min_minor = 0;
    std::uint32_t core_minor = core::interface::kInterfaceMinor;
    std::uint64_t schema_build = 0;
    std::string app_version;
    std::vector<std::uint32_t> record_versions_read;
    std::vector<std::uint32_t> record_versions_written;
    std::uint32_t record_write = 0;

    core::interface::Manifest to_core_manifest() const;
    core::interface::Hello to_hello(core::interface::Side side) const;
};

core::platform::Status manifest_from_c(const NexusAppManifest* raw, AppManifest& out);

core::platform::Status check_app_manifest(
    const AppManifest& manifest,
    std::uint32_t core_major = core::interface::kInterfaceMajor,
    std::uint32_t core_minor = core::interface::kInterfaceMinor,
    std::uint64_t expected_schema_build = 0);

core::platform::Status check_record_readability(const AppManifest& reader, const AppManifest& writer);

core::platform::Status check_swap_compatibility(
    const AppManifest& current,
    const AppManifest& candidate,
    bool require_rollback = true);

class AppModule {
public:
    AppModule() = default;
    AppModule(AppModule&& other) noexcept;
    AppModule& operator=(AppModule&& other) noexcept;
    AppModule(const AppModule&) = delete;
    AppModule& operator=(const AppModule&) = delete;
    ~AppModule();

    static core::platform::Status load(
        const std::string& path,
        AppModule& out,
        std::uint32_t core_major = core::interface::kInterfaceMajor,
        std::uint32_t core_minor = core::interface::kInterfaceMinor,
        std::uint64_t expected_schema_build = 0);

    bool valid() const { return handle_ != nullptr; }
    const std::string& path() const { return path_; }
    const AppManifest& manifest() const { return manifest_; }

    core::platform::Status run(
        core::interface::Side side,
        const core::platform::Handle& connection,
        bool expect_handover = false,
        std::uint32_t expected_held = 0,
        std::uint64_t heartbeat_timeout_ms = 0) const;

    void reset();

private:
    void* handle_ = nullptr;
    std::string path_;
    AppManifest manifest_;
    NexusAppRunFn run_server_ = nullptr;
    NexusAppRunFn run_window_ = nullptr;
};

}  // namespace nexus::app::runtime
