#include "fuzz_core_record.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    nexus::core::fuzz::fuzz_core_record_one(data, size);
    return 0;
}
