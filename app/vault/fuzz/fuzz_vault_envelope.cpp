#include "fuzz_vault_envelope.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    nexus::app::vault::fuzz::fuzz_vault_envelope_one(data, size);
    return 0;
}
