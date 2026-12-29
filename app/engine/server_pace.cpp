#include "server_pace.h"

#if defined(_WIN32)
#include <chrono>
#include <thread>
#else
#include <poll.h>
#endif

namespace nexus::app::engine {

bool wait_for_message(const core::platform::Handle& connection, int timeout_ms,
                      const std::vector<std::intptr_t>& sockets) {
    if (!connection.valid() || timeout_ms <= 0) return true;
#if defined(_WIN32)
    // A pipe end cannot be waited for with a time limit here: sleep a short slice, and the caller looks again.
    (void)sockets;
    std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms < 8 ? timeout_ms : 8));
    return true;
#else
    std::vector<struct pollfd> all;
    all.push_back({static_cast<int>(connection.get()), POLLIN, 0});
    for (const std::intptr_t socket : sockets) all.push_back({static_cast<int>(socket), POLLIN, 0});
    return ::poll(all.data(), static_cast<nfds_t>(all.size()), timeout_ms) != 0;    // an interrupted wait only looks sooner
#endif
}

}  // namespace nexus::app::engine
