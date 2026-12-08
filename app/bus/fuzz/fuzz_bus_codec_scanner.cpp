#include "fuzz_bus_codec_scanner.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    nexus::app::bus::fuzz::fuzz_bus_codec_scanner_one(data, size);
    return 0;
}
