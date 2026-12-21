// PORTS row 51 (v1 1.0.72, #1979): which implementation the behaviour test drives.
//
// The test (row51_test.cpp) replays tests/fixtures/v1-parity/row-51 through this binding and nothing else:
//   Gatherer             holds a line's start until its end arrives (v1 logstamp::WholeLines)
//   append_lines         one writer request per ready line (v1 logstamp::appendLines)
//   gather_shared_stderr the image swapped to takes the descriptor it shares with adopted drivers
//                        (v1 logstamp::useInheritedRelay)
//   drain_before_exec    partial lines written before the image is replaced (v1 logstamp::flushBeforeExec)
//
// ROW51_BIND_V1   drives v1's code from the legacy tree (src/server/log_stamp.*): the positive control, it passes.
// otherwise       drives v2. v2 at 2542e007f has no such code (no log-line gathering anywhere in app/, core/ or
//                 scripts/; app/engine/engine_main.cpp writes unbuffered fprintf(stderr) and drivers inherit that
//                 descriptor, app/drivers/process_posix.cpp), so `present` is false and every case reports MISSING.
//                 The port names its header in ROW51_V2_HEADER and maps the four names below to it; the test and
//                 the fixture do not change.

#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

#if defined(ROW51_BIND_V1)

#include "server/log_stamp.h"

namespace row51 {
inline constexpr const char* kBinding = "v1 src/server/log_stamp (main 01058c7a)";
inline constexpr bool kPresent = true;
inline constexpr std::size_t kMaxHeld = nexus::server::logstamp::WholeLines::kMaxHeld;
struct Gatherer {
    nexus::server::logstamp::WholeLines w;
    std::string take(std::string_view b) { return w.take(b); }
    std::string rest() { return w.rest(); }
};
inline bool append_lines(std::string_view ready, const std::function<bool(std::string_view)>& append) {
    return nexus::server::logstamp::appendLines(ready, append);
}
inline void gather_shared_stderr() { nexus::server::logstamp::useInheritedRelay(); }
inline void drain_before_exec() { nexus::server::logstamp::flushBeforeExec(); }
// v1 gathers only on a pipe (the relay); v2's shared destination is the core's boot.log, a regular file.
inline constexpr bool kGathersOnFile = false;
} // namespace row51

#elif defined(ROW51_V2_HEADER)

// The port's header (a quoted name, e.g. -DROW51_V2_HEADER='"app/engine/log_lines.h"') defines namespace row51
// with the names in the block below, and ROW51_V2_BINDING_DEFINED.
#include ROW51_V2_HEADER
#ifndef ROW51_V2_BINDING_DEFINED
#error "ROW51_V2_HEADER is present but does not define the row51 binding (see row51_binding.h)"
#endif

#else

namespace row51 {
inline constexpr const char* kBinding = "v2 (2542e007f): no log-line gathering for the engine's shared stderr";
inline constexpr bool kPresent = false;
inline constexpr std::size_t kMaxHeld = 64 * 1024;
struct Gatherer {
    std::string take(std::string_view) { return {}; }
    std::string rest() { return {}; }
};
inline bool append_lines(std::string_view, const std::function<bool(std::string_view)>&) { return false; }
inline void gather_shared_stderr() {}
inline void drain_before_exec() {}
inline constexpr bool kGathersOnFile = true;
} // namespace row51

#endif
