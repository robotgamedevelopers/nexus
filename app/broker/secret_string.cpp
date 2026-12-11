// nexus application, layer A7: SecretString's wipe, kept out of line so no caller's optimiser can drop it.
#include "app/broker/secret_string.h"

namespace nexus::app::broker {

void secure_wipe(void* ptr, std::size_t len) noexcept {
    if (ptr == nullptr || len == 0) return;
    volatile unsigned char* p = static_cast<volatile unsigned char*>(ptr);
    for (std::size_t i = 0; i < len; ++i) p[i] = 0;
#if defined(__GNUC__) || defined(__clang__)
    // The stores are volatile already; the barrier also tells the compiler the memory is read after this point.
    __asm__ __volatile__("" : : "r"(ptr) : "memory");
#endif
}

SecretString secret_concat(std::initializer_list<std::string_view> parts) {
    std::size_t total = 0;
    for (const std::string_view p : parts) total += p.size();
    SecretString out;
    out.reserve(total);
    for (const std::string_view p : parts) out.append(p);
    return out;
}

}  // namespace nexus::app::broker
