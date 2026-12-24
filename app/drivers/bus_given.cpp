#include "bus_given.h"

#include <charconv>
#include <system_error>

namespace nexus::app::drivers {

Status put_bus_given(store::Transaction& tx, const BusGive& give) {
    const std::string value = std::to_string(give.attempt);
    return tx.put(std::string(kBusGivenKind), std::to_string(give.bus_session), Bytes(value.begin(), value.end()),
                  store::SchemaVersion{1, 1, 1});
}

Status erase_bus_given(store::Transaction& tx, const BusGive& give) {
    return tx.erase(std::string(kBusGivenKind), std::to_string(give.bus_session));
}

std::uint64_t bus_attempt_given(const store::Store& store, std::uint64_t bus_session) {
    const auto rec = store.get(kBusGivenKind, std::to_string(bus_session));
    if (!rec || rec->value.empty()) return 0;
    const char* first = reinterpret_cast<const char*>(rec->value.data());
    const char* last = first + rec->value.size();
    std::uint64_t attempt = 0;
    const auto [end, ec] = std::from_chars(first, last, attempt);
    if (ec != std::errc() || end != last) return 0;  // not ours: no evidence, never a guess
    return attempt;
}

}  // namespace nexus::app::drivers
