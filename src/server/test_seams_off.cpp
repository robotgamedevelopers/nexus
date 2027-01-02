// The shipped program's test seams (server/test_seams.h): none. Nothing here reads the environment, and no seam's name
// is in the program (cmake/no_test_seams.cmake).

#include "server/test_seams.h"

namespace nexus::server::seams {

std::unique_ptr<store::Fs> storeFs(std::unique_ptr<store::Fs> fs) {
    return fs;
}

std::uint64_t heldWaitMs(std::uint64_t shipped) {
    return shipped;
}

std::optional<std::uint64_t> drainMs() {
    return std::nullopt;
}

std::uint64_t houseHoldMs() {
    return 0;
}

std::string lookHold() {
    return {};
}

} // namespace nexus::server::seams
