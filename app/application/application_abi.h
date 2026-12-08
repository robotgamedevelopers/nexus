// Nexus v2 Application Dynamic Module ABI (`libnexus_application.dylib` / `application.dylib`).
// Core host links ZERO Prax/Starlark/App libraries and loads this signed module in isolated
// `app window` and `app server` child processes over `core::interface`.
#pragma once

#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>

#if defined(_WIN32)
#define NEXUS_APP_EXPORT __declspec(dllexport)
#else
#define NEXUS_APP_EXPORT __attribute__((visibility("default")))
#endif

namespace nexus::app::application {

inline constexpr std::uint32_t kApplicationAbiMagic = 0x4E584132u; // "NXA2"
inline constexpr std::uint32_t kApplicationAbiVersion = 1u;
inline constexpr std::uint32_t kNxioCapMagic = 0x4F49584Eu;        // "NXIO"
inline constexpr std::uint32_t kNxioMachMsgId = 0x4E58494Fu;       // "NXIO"

struct AppleIoSurfaceCap {
    std::uint32_t magic = kNxioCapMagic;
    std::uint32_t slot = 0;
    std::uint64_t token = 0;
    char name[48]{};
};
static_assert(sizeof(AppleIoSurfaceCap) == 64, "AppleIoSurfaceCap wire layout must be 64 bytes");

struct AppBuildConfig {
    std::string build_tag = "v2-default";
    std::uint32_t accent_rgba = 0x5CB4EFFFu;
    std::string fault_mode = "none"; // "none", "crash_start", "crash_probation", "crash_after_ticks"
    std::uint32_t crash_after_ticks = 0;

    std::string encode() const {
        std::ostringstream oss;
        oss << "NXBLD1\n"
            << "build_tag " << build_tag << "\n"
            << "accent_rgba " << accent_rgba << "\n"
            << "fault_mode " << fault_mode << "\n"
            << "crash_after_ticks " << crash_after_ticks << "\n";
        return oss.str();
    }

    static bool decode(const std::string& text, AppBuildConfig& out) {
        out = AppBuildConfig{};
        std::istringstream iss(text);
        std::string header;
        if (!std::getline(iss, header)) return false;
        if (!header.empty() && header.back() == '\r') header.pop_back();
        if (header != "NXBLD1") return false;
        std::string key;
        while (iss >> key) {
            if (key == "build_tag") iss >> out.build_tag;
            else if (key == "accent_rgba") iss >> out.accent_rgba;
            else if (key == "fault_mode") iss >> out.fault_mode;
            else if (key == "crash_after_ticks") iss >> out.crash_after_ticks;
            else {
                std::string rest;
                std::getline(iss, rest);
            }
        }
        return true;
    }
};

} // namespace nexus::app::application

extern "C" {

struct NexusAppLaunchArgs {
    int connection_fd;
    const char* app_dir;
    const char* repo_root;
    std::uint32_t initial_width_px;
    std::uint32_t initial_height_px;
    float initial_scale;
};

struct NexusApplicationApiV2 {
    std::uint32_t abi_magic;
    std::uint32_t abi_version;
    std::uint32_t interface_major;
    std::uint32_t interface_minor;
    int (*run_app_window)(const NexusAppLaunchArgs* args);
    int (*run_app_server)(const NexusAppLaunchArgs* args);
};

using GetNexusApplicationApiV2Fn = const NexusApplicationApiV2* (*)();

NEXUS_APP_EXPORT const NexusApplicationApiV2* nexus_application_api_v2();

} // extern "C"
