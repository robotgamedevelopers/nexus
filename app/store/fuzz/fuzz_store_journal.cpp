#include "fuzz_store_journal.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    nexus::app::store::fuzz::fuzz_store_journal_one(data, size);
    return 0;
}
