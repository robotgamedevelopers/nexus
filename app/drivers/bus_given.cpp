#include "bus_given.h"

#include <charconv>
#include <system_error>

namespace nexus::app::drivers {

namespace {
constexpr std::string_view kQueuedMark = " queued";
}

Status put_bus_given(store::Transaction& tx, const BusGive& give, BusGivenAs as) {
    std::string value = std::to_string(give.attempt);
    if (as == BusGivenAs::Queued) value += kQueuedMark;
    return tx.put(std::string(kBusGivenKind), std::to_string(give.bus_session), Bytes(value.begin(), value.end()),
                  store::SchemaVersion{1, 1, 1});
}

Status erase_bus_given(store::Transaction& tx, const BusGive& give) {
    return tx.erase(std::string(kBusGivenKind), std::to_string(give.bus_session));
}

BusGiven bus_given(const store::Store& store, std::uint64_t bus_session) {
    const auto rec = store.get(kBusGivenKind, std::to_string(bus_session));
    if (!rec || rec->value.empty()) return {};
    const std::string value(rec->value.begin(), rec->value.end());
    const char* last = value.data() + value.size();
    BusGiven given;
    const auto [end, ec] = std::from_chars(value.data(), last, given.attempt);
    if (ec != std::errc()) return {};  // not ours: no evidence, never a guess
    const std::string_view mark(end, static_cast<std::size_t>(last - end));
    if (mark == kQueuedMark) {
        given.as = BusGivenAs::Queued;
    } else if (!mark.empty()) {
        return {};
    }
    return given;
}

Status put_person_given(store::Transaction& tx, const std::string& session_id, const std::string& request) {
    return tx.put(std::string(kPersonGivenKind), session_id, Bytes(request.begin(), request.end()),
                  store::SchemaVersion{1, 1, 1});
}

Status erase_person_given(store::Transaction& tx, const std::string& session_id) {
    return tx.erase(std::string(kPersonGivenKind), session_id);
}

std::string person_given(const store::Store& store, const std::string& session_id) {
    const auto rec = store.get(kPersonGivenKind, session_id);
    return rec ? std::string(rec->value.begin(), rec->value.end()) : std::string();
}

}  // namespace nexus::app::drivers
