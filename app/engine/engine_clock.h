#pragma once

#include "app/bus/traits.h"

#include <chrono>
#include <cstdint>

namespace nexus::app::engine {

// The engine's one source of time for budgets, retries and input timing. Production passes no clock and reads
// the steady clock; a test that sets EngineConfig::clock_override passes it here, so every time the engine reads
// is that clock's, and nothing a test checks depends on how fast the machine runs.
inline std::chrono::steady_clock::time_point engine_steady_now(const bus::Clock* injected) {
    if (injected == nullptr) return std::chrono::steady_clock::now();
    return std::chrono::steady_clock::time_point(std::chrono::milliseconds(injected->now_ms()));
}

// The jobs layer's wall seconds: the injected clock's when there is one, else the system clock's.
inline std::int64_t engine_wall_seconds(const bus::Clock* injected) {
    if (injected != nullptr) return static_cast<std::int64_t>(injected->now_ms() / 1000u);
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

}  // namespace nexus::app::engine
