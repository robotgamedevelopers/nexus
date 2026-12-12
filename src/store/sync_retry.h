#pragma once

#include <cerrno>

namespace nexus::store {

// EINTR interrupted the call. Any other error, in particular EIO, must reach
// the journal: a subsequent successful sync cannot repair a failed write.
template<class Sync>
int sync_retry(Sync sync) {
    int result;
    do {
        result = sync();
    } while (result == -1 && errno == EINTR);
    return result;
}

} // namespace nexus::store
