#include "server/home.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>

#include "accounts/registry.h"
#include "config.h"

namespace nexus::server {

bool serverHome(const char* home, std::string* resolved, std::string* top, std::string* dir, std::string* why) {
    if (home == nullptr || *home == 0) {
        *why = "HOME is not set, so nexus-server has no home (HOME/.nexus/server) and no ~ for the drivers file or the "
            "accounts; start it with HOME set to your home directory";
        return false;
    }
    std::string h = home;
    while (h.size() > 1 && h.back() == '/') {
        h.pop_back();
    }
    *resolved = h;
    *top = (h == "/" ? std::string() : h) + "/.nexus";
    *dir = *top + "/server";
    return true;
}

bool readServerConfig(const std::string& text, const std::string& path, ServerSettings* out,
        std::vector<std::string>* warnings, std::string* why) {
    const Config c = parseConfig(text, path, kServerConfigKeys, kServerConfigListKeys);
    *warnings = c.warnings;
    why->clear();
    std::vector<std::string> errors = c.errors;
    *out = ServerSettings{};
    auto machine = c.values.find("machine");
    if (machine != c.values.end()) {
        if (accounts::isMachine(machine->second)) {
            out->machine = machine->second;
        } else {
            errors.push_back(path + ": machine " + machine->second + " is not a host name: 1 to 253 letters, digits, "
                "'-' or '.', not starting with '-' or '.', as an AI's instance names it (docs/accounts.md)");
        }
    }
    auto claude = c.values.find("claude");
    if (claude != c.values.end()) {
        if (!claude->second.empty() && claude->second[0] == '/') {
            out->claude = claude->second;
        } else {
            errors.push_back(path + ": claude " + claude->second + " is not an absolute path to the claude program");
        }
    }
    if (const auto launcher = c.values.find("bus-launcher"); launcher != c.values.end()) {
        const auto& name = launcher->second;
        const std::filesystem::path program(name);
        if (accounts::isDir(name) && program.has_filename() && program.lexically_normal().native() == name) {
            out->busLauncher = name;
        } else {
            errors.push_back(path + ": bus-launcher requires a normalized absolute executable path");
        }
    }
    if (const auto lines = c.lists.find("dashboard"); lines != c.lists.end()) {
        for (const auto& [number, value] : lines->second) {
            const std::string where = path + " line " + std::to_string(number) + ": ";
            sync::Dashboard d;
            std::string problem;
            if (!sync::parseDashboardLine(value, &d, &problem)) {
                errors.push_back(where + problem);
                continue;
            }
            const bool twice = std::any_of(out->dashboards.begin(), out->dashboards.end(),
                [&](const sync::Dashboard& x) { return x.name == d.name; });
            if (twice) {
                errors.push_back(where + "the dashboard name \"" + d.name + "\" is given twice; give each tab its own");
                continue;
            }
            if (out->dashboards.size() == sync::kDashboardsMax) {
                errors.push_back(where + "more than " + std::to_string(sync::kDashboardsMax) + " dashboards");
                continue;
            }
            out->dashboards.push_back(std::move(d));
        }
    }
    for (const std::string& e : errors) {
        *why += (why->empty() ? "" : "; ") + e;
    }
    return errors.empty();
}

std::string serverMachine(const std::string& configured, const std::string& hostName) {
    if (!configured.empty()) {
        return configured;
    }
    const std::string shortName = hostName.substr(0, hostName.find('.'));
    return accounts::isMachine(shortName) ? shortName : std::string();
}

namespace {
bool sameName(const std::string& a, const std::string& b) {
    return !b.empty() && a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
    });
}
} // namespace

bool sameMachine(const std::string& machine, const std::string& self, const std::string& hostName) {
    return sameName(machine, self) || sameName(machine, hostName);
}

std::string accountsDir(const std::string& home) {
    std::string h = home;
    while (!h.empty() && h.back() == '/') {
        h.pop_back();
    }
    return h + "/" + kAccountsUnderHome;
}

std::string sandboxBinOf(const std::string& self) {
    const std::string::size_type slash = self.rfind('/');
    if (self.empty() || self.front() != '/' || slash == std::string::npos || slash + 1 == self.size()) {
        return std::string();
    }
    return self.substr(0, slash) + "/sandbox";
}

std::string serverBundleProgramOf(const std::string& self) {
    const std::string tail = "/bin/nexus-server";
    if (self.empty() || self.front() != '/' || self.size() <= tail.size() ||
        self.compare(self.size() - tail.size(), tail.size(), tail) != 0) {
        return std::string();
    }
    return self.substr(0, self.size() - std::strlen("nexus-server")) + kServerBundleProgram;
}

std::string machOUuid(const std::string& image) {
    // mach_header_64: magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved (8 x 4 bytes); then
    // each load command: cmd, cmdsize, its body. Little-endian (arm64 and x86_64).
    const auto u32 = [&image](std::size_t at) {
        return std::uint32_t(std::uint8_t(image[at])) | std::uint32_t(std::uint8_t(image[at + 1])) << 8 |
               std::uint32_t(std::uint8_t(image[at + 2])) << 16 | std::uint32_t(std::uint8_t(image[at + 3])) << 24;
    };
    constexpr std::uint32_t kMagic64 = 0xfeedfacf;
    constexpr std::uint32_t kLcUuid = 0x1b;
    constexpr std::size_t kHeader = 32;
    if (image.size() < kHeader || u32(0) != kMagic64) {
        return std::string();
    }
    const std::uint32_t ncmds = u32(16);
    std::size_t at = kHeader;
    for (std::uint32_t i = 0; i < ncmds; ++i) {
        if (image.size() - at < 8) {
            return std::string();
        }
        const std::uint32_t cmd = u32(at);
        const std::uint32_t size = u32(at + 4);
        if (size < 8 || size > image.size() - at) {
            return std::string();
        }
        if (cmd == kLcUuid) {
            return size >= 24 ? image.substr(at + 8, 16) : std::string();
        }
        at += size;
    }
    return std::string();
}

bool entersServerBundle(const std::string& self, const std::string& selfUuid, const std::string& bundleUuid) {
    return !serverBundleProgramOf(self).empty() && selfUuid.size() == 16 && selfUuid == bundleUuid;
}

} // namespace nexus::server
