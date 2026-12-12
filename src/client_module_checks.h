#pragma once

#include "client_reload_attempts.h"
#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace nexus {

// The descriptor stays open over package verification and loading. The times
// distinguish a write to the same inode from the original snapshot.
struct ModuleFile {
    std::uint64_t device, inode;
    std::int64_t size, modified, modifiedNs, changed, changedNs;
    bool operator==(const ModuleFile&) const = default;
};

using ModuleHash = std::array<std::uint8_t, 20>;

// The macOS 26 target signs one SHA-256 CodeDirectory per slice. Only parse
// this layout, with big-endian lengths bounded by the mapped signature.
inline std::span<const std::uint8_t> moduleDirectory(std::span<const std::uint8_t> bytes) {
    const auto word = [](const std::uint8_t* p) {
        return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | p[3];
    };
    if (bytes.size() < 12 || word(bytes.data()) != 0xfade0cc0) return {}; // embedded signature
    const auto length = word(bytes.data() + 4), count = word(bytes.data() + 8);
    if (length < 12 || length > bytes.size() || count > (length - 12) / 8) return {};
    std::span<const std::uint8_t> result;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto* slot = bytes.data() + 12 + i * 8;
        if (word(slot) != 0) continue; // primary CodeDirectory
        const auto offset = word(slot + 4);
        if (!result.empty() || offset < 12 + count * 8 || offset > length || length - offset < 44) return {};
        const auto* cd = bytes.data() + offset;
        const auto size = word(cd + 4);
        if (word(cd) != 0xfade0c02 || size < 44 || size > length - offset || cd[36] != 32 || cd[37] != 2)
            return {};
        result = bytes.subspan(offset, size);
    }
    return result;
}

// The host may accept a local build without an Apple team. Team builds also
// require kernel enforcement and a match to the mapped image before use.
template<class CheckFile, class Open, class MappedHash, class Activate>
ReloadOutcome attemptModule(bool team, const std::optional<ModuleHash>& verified,
                            CheckFile check, Open open, MappedHash mapped, Activate activate) {
    if ((team && !verified) || !check() || !open() || !check()) return ReloadOutcome::Failed;
    if (team && mapped() != verified) return ReloadOutcome::Failed;
    return activate();
}

}  // namespace nexus
