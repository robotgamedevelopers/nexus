#pragma once

#include "status.h"

#include <cstdint>
#include <string>

namespace nexus::app::store::win32_detail {

// Win32 MoveFileExW flags required for durable atomic rename (state.md M10).
// Verified against MOVEFILE_REPLACE_EXISTING / MOVEFILE_WRITE_THROUGH via static_assert in win32_fs.cpp.
inline constexpr std::uint32_t kMoveFileReplaceExisting = 0x1u;
inline constexpr std::uint32_t kMoveFileWriteThrough = 0x8u;
inline constexpr std::uint32_t kDurableRenameFlags = kMoveFileReplaceExisting | kMoveFileWriteThrough;

struct FileIdentity {
    std::uint32_t volume_serial = 0;
    std::uint32_t index_high = 0;
    std::uint32_t index_low = 0;
    bool is_reparse = false;
};

enum class LockProbeResult {
    Acquired,      // Probe handle atomically acquired the exclusive lock (handing-over process already released).
    LockedByOther, // ERROR_LOCK_VIOLATION: handing-over process still holds the exclusive lock on dir/lock.
    Failed,        // Unexpected Win32 error while probing dir/lock.
};

enum class AdoptAction {
    None,
    TakeProbedLock,        // Adopt using the newly locked probe handle (owns_lock_range = true).
    DuplicateHandedHandle, // Adopt by duplicating the verified handed handle (owns_lock_range = false).
};

struct AdoptDecision {
    Status status = Status::ok();
    AdoptAction action = AdoptAction::None;
};

// Pure decision function for Win32Fs::adopt_lock (state.md M10):
// Validates the handed descriptor/handle, rejects reparse points and mismatched file identities,
// and adopts the handover lock cleanly whether the handing-over process still holds the byte-range
// lock (LockedByOther -> duplicate handed handle) or already released it (Acquired -> take probed lock).
inline AdoptDecision decide_adopt_lock(const std::string& dir, int descriptor, bool handed_valid,
                                       const FileIdentity& handed_id, const FileIdentity& named_id,
                                       LockProbeResult probe, Status probe_error = Status::ok()) {
    if (descriptor < 0 || !handed_valid) {
        return {Status::failed("handed lock descriptor for " + dir + " is not an open handle"), AdoptAction::None};
    }
    if (handed_id.is_reparse || named_id.is_reparse) {
        return {Status::refused("reparse point or symlink refused: " + dir), AdoptAction::None};
    }
    if (handed_id.volume_serial != named_id.volume_serial ||
        handed_id.index_high != named_id.index_high ||
        handed_id.index_low != named_id.index_low) {
        return {Status::failed("handed lock descriptor does not match " + dir), AdoptAction::None};
    }
    switch (probe) {
        case LockProbeResult::LockedByOther:
            return {Status::ok(), AdoptAction::DuplicateHandedHandle};
        case LockProbeResult::Acquired:
            return {Status::ok(), AdoptAction::TakeProbedLock};
        case LockProbeResult::Failed:
            return {probe_error.is_ok() ? Status::failed("LockFileEx probe failed for " + dir) : std::move(probe_error),
                    AdoptAction::None};
    }
    return {Status::failed("unexpected lock probe state for " + dir), AdoptAction::None};
}

} // namespace nexus::app::store::win32_detail
