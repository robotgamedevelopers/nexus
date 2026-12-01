#include "credits_bubble.h"

#include <array>

namespace nexus {

std::string outOfCreditsLine(std::string_view account) {
    std::string line(kOutOfCredits);
    if (!account.empty()) {
        line += " on ";
        line += account;
    }
    return line;
}

std::string resetsAtLine(const std::tm& local) {
    static constexpr std::array<const char*, 7> kDays{"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static constexpr std::array<const char*, 12> kMonths{"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep",
                                                         "Oct", "Nov", "Dec"};
    const int day = local.tm_wday >= 0 && local.tm_wday < 7 ? local.tm_wday : 0;
    const int month = local.tm_mon >= 0 && local.tm_mon < 12 ? local.tm_mon : 0;
    const int hour = local.tm_hour % 12 == 0 ? 12 : local.tm_hour % 12;
    const std::string minutes = (local.tm_min < 10 ? "0" : "") + std::to_string(local.tm_min);
    return std::string("Resets at ") + kDays[std::size_t(day)] + " " + std::to_string(local.tm_mday) + " " +
        kMonths[std::size_t(month)] + ", " + std::to_string(hour) + ":" + minutes + (local.tm_hour < 12 ? " AM" : " PM");
}

std::string resetsAtLine(std::uint64_t resetAt) {
    if (resetAt == 0) return {};
    const std::time_t t = static_cast<std::time_t>(resetAt);
    std::tm local{};
#if defined(_WIN32)
    if (localtime_s(&local, &t) != 0) return {};
#else
    if (localtime_r(&t, &local) == nullptr) return {};
#endif
    return resetsAtLine(local);
}

} // namespace nexus
