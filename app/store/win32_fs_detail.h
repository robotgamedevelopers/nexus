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

// Result of UnlockFileEx on the handed handle's FILE_OBJECT:
// On Windows, byte-range locks are owned by (Process, FILE_OBJECT). UnlockFileEx succeeds ONLY
// if the handed handle's FILE_OBJECT itself owns the lock; any separate unlocked CreateFileW
// handle fails with ERROR_NOT_LOCKED even when another handle holds the lock.
enum class HandedUnlockResult {
    Unlocked,
    NotLocked,
    Failed,
};

// Result of immediately locking a fresh independent CreateFileW handle (distinct FILE_OBJECT)
// so the adopter owns its own lock range and closing the old holder cannot drop it.
enum class ProbeLockResult {
    NotAttempted,
    Acquired,
    LockViolation,
    Failed,
};

// Pure decision function for Win32Fs::adopt_lock (state.md M10):
// 1. Validates descriptor, handle, non-reparse, and exact file identity against dir/lock.
// 2. Requires UnlockFileEx(handed) == Unlocked (proving the handed handle itself held the lock).
// 3. Requires LockFileEx(probe) == Acquired on a fresh independent FILE_OBJECT so the adopter
//    owns the exclusive lock range independently of the old holder.
inline Status decide_adopt_lock(const std::string& dir, int descriptor, bool handed_valid,
                                const FileIdentity& handed_id, const FileIdentity& named_id,
                                HandedUnlockResult handed_unlock, ProbeLockResult probe_lock,
                                Status unlock_error = Status::ok(), Status probe_error = Status::ok()) {
    if (descriptor < 0 || !handed_valid) {
        return Status::failed("handed lock descriptor for " + dir + " is not an open handle");
    }
    if (handed_id.is_reparse || named_id.is_reparse) {
        return Status::refused("reparse point or symlink refused: " + dir);
    }
    if (handed_id.volume_serial != named_id.volume_serial ||
        handed_id.index_high != named_id.index_high ||
        handed_id.index_low != named_id.index_low) {
        return Status::failed("handed lock descriptor does not match " + dir);
    }
    switch (handed_unlock) {
        case HandedUnlockResult::Unlocked:
            break;
        case HandedUnlockResult::NotLocked:
            return Status::busy("handed lock descriptor for " + dir + " does not hold the exclusive lock");
        case HandedUnlockResult::Failed:
            return unlock_error.is_ok() ? Status::failed("UnlockFileEx(handed) failed for " + dir)
                                        : std::move(unlock_error);
    }
    switch (probe_lock) {
        case ProbeLockResult::Acquired:
            return Status::ok();
        case ProbeLockResult::LockViolation:
            return Status::busy(dir + " is locked by another process");
        case ProbeLockResult::NotAttempted:
        case ProbeLockResult::Failed:
            return probe_error.is_ok() ? Status::failed("LockFileEx(adopt_lock) failed for " + dir)
                                       : std::move(probe_error);
    }
    return Status::failed("unexpected adopt_lock state for " + dir);
}

} // namespace nexus::app::store::win32_detail
