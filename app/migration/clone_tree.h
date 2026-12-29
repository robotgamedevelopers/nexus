#pragma once

#include "v1_types.h"

#include <string>

namespace nexus::app::migration {

// One entry of a directory, a file or a whole directory, into another as it is: its bytes, modes and times, a link as a link. On macOS one
// clonefile(2) call, which takes a directory of any size whole and no room, where the disk can; else a copy. A socket or
// a pipe is nothing of a conversation's: the copy leaves it. `to_name` must not be there. Nothing is
// synced: sync_disk() once, when all is there.
[[nodiscard]] Status clone_entry(int from_dir, const std::string& name, int to_dir, const std::string& to_name,
                                 const std::string& what);
// What was written on the disk of `fd`, on the disk.
[[nodiscard]] Status sync_disk(int fd);

}  // namespace nexus::app::migration
