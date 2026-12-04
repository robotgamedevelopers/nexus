// Which WSL the Linux build runs in. Nexus on Windows needs WSL2 (docs/windows.md): under WSL1, which translates Linux's
// calls on Windows's own kernel, the server's build and tests are not dependable, so setup and the window's relay
// refuse it with one line that names the fix.
//
// WSL1 reports a kernel release of Microsoft's own, such as "4.4.0-26100-Microsoft"; WSL2 runs a real Linux kernel whose
// release names it, such as "6.6.87.2-microsoft-standard-WSL2". Read from /proc/sys/kernel/osrelease.

#pragma once

#include <string>
#include <string_view>

namespace nexus {

// True when `osrelease` (the kernel release, as /proc/sys/kernel/osrelease holds it) is WSL1's.
inline bool isWsl1(std::string_view osrelease) {
    while (!osrelease.empty() && (osrelease.back() == '\n' || osrelease.back() == '\r' || osrelease.back() == ' '))
        osrelease.remove_suffix(1);
    constexpr std::string_view kWsl1 = "-Microsoft";
    return osrelease.size() >= kWsl1.size() && osrelease.substr(osrelease.size() - kWsl1.size()) == kWsl1;
}

// The one line that refuses WSL1, with the fix for the distribution `distro` (WSL_DISTRO_NAME; "<distro>" when unknown)
// and what to do after it (`then`).
inline std::string wsl1Refusal(const std::string& distro, const std::string& then = "run this again") {
    const std::string name = distro.empty() ? "<distro>" : distro;
    return "this is WSL1, and nexus needs WSL2: in Windows run `wsl --set-version " + name + " 2` (a machine without "
           "virtualisation cannot run WSL2: docs/windows.md), then " + then;
}

} // namespace nexus
