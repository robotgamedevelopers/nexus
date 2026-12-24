#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "nexus/vault/types.h"

namespace nexus::app::vault::fs {

enum class FsOp {
    open_temp,
    write_temp,
    sync_temp,
    close_temp,
    rename_temp,
    sync_dir,
    mkdir_dir,
};

// Optional test hook returning non-ok status to simulate crash/disk/permission/sync faults cleanly without modifying
// production filesystem semantics.
using FaultHook = std::function<Status(FsOp op, const std::string& path)>;

void set_fault_hook_for_test(FaultHook hook);

Status ensure_private_dir(const std::string& path);
// Makes the name of the directory `path` durable by syncing its parent (nothing to do on Windows).
Status sync_parent_of(const std::string& path);
Status durable_replace(const std::string& path, const void* data, std::size_t len);
// Like durable_replace, but never over an existing file: the bytes are written to a temporary file which is then
// linked to `path` (POSIX link(2), which fails if `path` exists; Windows: a move that does not replace). When `path`
// already exists nothing is changed and *existed is set.
Status durable_create_new(const std::string& path, const void* data, std::size_t len, bool* existed = nullptr);
Status secure_read_file(const std::string& path, std::size_t max_bytes, SecretBytes& out,
                        bool require_mode_0600 = false);
Status secure_read_public_file(const std::string& path, std::size_t max_bytes, std::string& out);
Status check_private_regular_file(const std::string& path, std::uint64_t expected_uid = ~std::uint64_t{0});

class SlotLock {
public:
    SlotLock() = default;
    ~SlotLock();
    SlotLock(const SlotLock&) = delete;
    SlotLock& operator=(const SlotLock&) = delete;
    SlotLock(SlotLock&& other) noexcept;
    SlotLock& operator=(SlotLock&& other) noexcept;

    static Status acquire(const std::string& lock_path, SlotLock& out);
    void release() noexcept;
    bool held() const noexcept { return handle_ >= 0; }

private:
    std::intptr_t handle_ = -1;
};

} // namespace nexus::app::vault::fs
