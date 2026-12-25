#include "server_pace.h"

#if defined(_WIN32)
#include <chrono>
#include <thread>
#else
#include <poll.h>
#endif

namespace nexus::app::engine {

bool wait_for_message(const core::platform::Handle& connection, int timeout_ms) {
    if (!connection.valid() || timeout_ms <= 0) return true;
#if defined(_WIN32)
    // A pipe end cannot be waited for with a time limit here: sleep a short slice, and the caller looks again.
    std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms < 8 ? timeout_ms : 8));
    return true;
#else
    struct pollfd p {};
    p.fd = static_cast<int>(connection.get());
    p.events = POLLIN;
    return ::poll(&p, 1, timeout_ms) != 0;    // an interrupted wait only looks sooner
#endif
}

}  // namespace nexus::app::engine
