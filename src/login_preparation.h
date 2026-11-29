// Outcome of enrolling one configured OAuth slot. An acknowledgment alone cannot complete enrollment.
#pragma once
namespace nexus {
enum class SlotEnrollment { Pending, Verified, Failed };
constexpr SlotEnrollment slotEnrollment(bool needsLogin, bool acknowledged, bool ownsOffer) {
    if (!needsLogin) return SlotEnrollment::Verified;
    return acknowledged && !ownsOffer ? SlotEnrollment::Failed : SlotEnrollment::Pending;
}
} // namespace nexus
