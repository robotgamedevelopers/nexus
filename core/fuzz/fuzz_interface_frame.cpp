#include "fuzz_interface_frame.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    nexus::core::fuzz::fuzz_interface_frame_one(data, size);
    return 0;
}
