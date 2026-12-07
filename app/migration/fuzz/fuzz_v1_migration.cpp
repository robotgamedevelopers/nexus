#include "fuzz_v1_migration.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    nexus::app::migration::fuzz::fuzz_one_input(data, size);
    return 0;
}
