#include "fuzz_link_packet.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    nexus::core::fuzz::fuzz_link_packet_one(data, size);
    return 0;
}
