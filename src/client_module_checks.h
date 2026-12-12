#pragma once

#include <cstdint>

namespace nexus {

// The descriptor stays open over package verification and loading. The times
// distinguish a write to the same inode from the original snapshot.
struct ModuleFile {
    std::uint64_t device, inode;
    std::int64_t size, modified, modifiedNs, changed, changedNs;
    bool operator==(const ModuleFile&) const = default;
};

// A team-signed process also needs library validation at map time. Identity
// checks by pathname alone cannot supply that guarantee.
inline bool canLoadModule(bool team, bool runtime, bool validationDisabled,
                          const ModuleFile& pinned, const ModuleFile& current) {
    return (!team || (runtime && !validationDisabled)) && pinned == current;
}

}  // namespace nexus
