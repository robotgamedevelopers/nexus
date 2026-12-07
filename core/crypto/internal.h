// Internal byte-order, pointer-range, and PQ RNG guard helpers shared by core/crypto translation units.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace nexus::core::crypto::internal {

inline std::uint32_t load_le32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

inline void store_le32(std::uint32_t v, std::uint8_t* p) noexcept {
    p[0] = static_cast<std::uint8_t>(v); p[1] = static_cast<std::uint8_t>(v >> 8);
    p[2] = static_cast<std::uint8_t>(v >> 16); p[3] = static_cast<std::uint8_t>(v >> 24);
}

inline std::uint64_t load_be64(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint64_t>(p[0]) << 56) | (static_cast<std::uint64_t>(p[1]) << 48) |
           (static_cast<std::uint64_t>(p[2]) << 40) | (static_cast<std::uint64_t>(p[3]) << 32) |
           (static_cast<std::uint64_t>(p[4]) << 24) | (static_cast<std::uint64_t>(p[5]) << 16) |
           (static_cast<std::uint64_t>(p[6]) << 8) | static_cast<std::uint64_t>(p[7]);
}

inline void store_be64(std::uint64_t v, std::uint8_t* p) noexcept {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(v >> (56 - 8 * i));
}

// Total-order pointer range overlap check (well-defined in C++17 across arbitrary buffers).
inline bool ranges_overlap(const void* a, std::size_t a_len, const void* b, std::size_t b_len) noexcept {
    if (a_len == 0 || b_len == 0) return false;
    const auto* a0 = static_cast<const std::uint8_t*>(a);
    const auto* b0 = static_cast<const std::uint8_t*>(b);
    const std::less<const std::uint8_t*> lt{};
    return lt(a0, b0 + b_len) && lt(b0, a0 + a_len);
}

enum class PqRngMode : std::uint8_t { Disabled = 0, SeededKeygen32 = 1, DeterministicSign32 = 2 };
enum class PqRngFault : std::uint8_t { None = 0, DisabledOnCall = 1, WrongLength = 2, ExtraCall = 3, SuppressCall = 4 };

class ScopedPqRngMode {
public: ScopedPqRngMode(PqRngMode mode, const std::uint8_t* seed = nullptr) noexcept;
    ~ScopedPqRngMode();
    ScopedPqRngMode(const ScopedPqRngMode&) = delete;
    ScopedPqRngMode& operator=(const ScopedPqRngMode&) = delete;
    bool ok(std::size_t expected_calls) const noexcept;
private: bool nested_ = false;
};

class ScopedPqRngFault {
public: explicit ScopedPqRngFault(PqRngFault fault) noexcept;
    ~ScopedPqRngFault();
    ScopedPqRngFault(const ScopedPqRngFault&) = delete;
    ScopedPqRngFault& operator=(const ScopedPqRngFault&) = delete;
};

}  // namespace nexus::core::crypto::internal
