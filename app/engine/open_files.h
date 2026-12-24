// How many descriptors this process may open, and how many of them outbound calls may hold at once (row 1.11 with row
// 3.8). SeatEndpointManager raises the soft limit to the hard one before this is asked.
#pragma once

#include "app/engine/async_jobs.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

#if !defined(_WIN32)
#include <sys/resource.h>
#endif

namespace nexus::app::engine {

// The soft limit in force; 0 when there is none or it cannot be read.
inline std::uint64_t open_file_soft_limit() noexcept {
#if defined(_WIN32)
    return 0;
#else
    struct rlimit lim {};
    if (::getrlimit(RLIMIT_NOFILE, &lim) != 0 || lim.rlim_cur == RLIM_INFINITY) return 0;
    return static_cast<std::uint64_t>(lim.rlim_cur);
#endif
}

// A quarter of the limit, so the store, the seats' endpoints and the drivers keep the rest; and at most half of the job
// pool, so other jobs always find room in it. Calls past it wait for a slot (descriptor_slots.h); none is refused.
inline std::size_t outbound_descriptor_slots(std::uint64_t soft_limit) noexcept {
    const std::size_t half_the_pool = kMaxRunningAsyncJobs / 2;
    if (soft_limit == 0) return half_the_pool;
    return std::max<std::size_t>(1, std::min<std::uint64_t>(soft_limit / 4, half_the_pool));
}

}  // namespace nexus::app::engine
