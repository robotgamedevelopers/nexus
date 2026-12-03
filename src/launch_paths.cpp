#include "launch_paths.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace nexus {

std::string systemDirectory() {
#if defined(_WIN32)
    wchar_t dir[MAX_PATH];
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, dir, static_cast<int>(n), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, dir, static_cast<int>(n), out.data(), bytes, nullptr, nullptr);
    return out;
#else
    return {};
#endif
}

std::string systemWsl() {
    return wslIn(systemDirectory());
}

} // namespace nexus
