#include "fuzz_boot_and_supervisor.h"

#include <string>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {
std::string worker_scratch_dir() {
#if defined(_WIN32)
    return "fuzz-bs-" + std::to_string(_getpid());
#else
    return "/tmp/nexus-fuzz-bs-" + std::to_string(static_cast<unsigned long>(::getpid()));
#endif
}
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    static const std::string root = worker_scratch_dir();
    nexus::core::fuzz::fuzz_boot_and_supervisor_one(data, size, root);
    return 0;
}
