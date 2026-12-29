#pragma once

#include "v1_types.h"

#include <cstdint>
#include <string>

namespace nexus::app::migration {

struct HomesCheckReport {
    std::size_t trees = 0;
    std::uint64_t entries = 0;  // of v1's
    std::uint64_t bytes = 0;    // in its files
};

// Whether each directory the import took whole (importer.h kHomesToCheck) has in v2 what it has in v1, all the way down: the same
// names and kinds, each file's size and time of change, each link's target. It reads no file. All the same: the list goes, and with
// it what keeps the AIs held beside the person's word. For after v2 is up, every AI held: nothing has written in either since the
// import. Ok, with nothing counted, when there is no list.
[[nodiscard]] Status check_homes(const std::string& v1_dir, const std::string& v2_dir, HomesCheckReport& report);

}  // namespace nexus::app::migration
