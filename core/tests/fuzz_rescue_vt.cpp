#include <cstddef>
#include <cstdint>

#include "fuzz_rescue_vt.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    nexus::core::fuzz::fuzz_rescue_vt_one(data, size);
    return 0;
}
