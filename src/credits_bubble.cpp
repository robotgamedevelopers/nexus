#include "credits_bubble.h"

namespace nexus {

std::string resetsAtLine(const std::tm& local, std::string_view pattern, const UiClockNames& names) {
    const int day = local.tm_wday >= 0 && local.tm_wday < 7 ? local.tm_wday : 0;
    const int month = local.tm_mon >= 0 && local.tm_mon < 12 ? local.tm_mon : 0;
    const int hour = local.tm_hour % 12 == 0 ? 12 : local.tm_hour % 12;
    const auto two = [](int n) { return (n < 10 ? "0" : "") + std::to_string(n); };
    return uiFormat(pattern, {{"weekday", names.weekdays[std::size_t(day)]}, {"day", std::to_string(local.tm_mday)},
        {"month", names.months[std::size_t(month)]}, {"year", std::to_string(local.tm_year + 1900)},
        {"hour12", std::to_string(hour)}, {"hour24", two(local.tm_hour)}, {"minute", two(local.tm_min)},
        {"ampm", local.tm_hour < 12 ? names.am : names.pm}});
}

std::string resetsAtLine(std::uint64_t resetAt, std::string_view pattern, const UiClockNames& names) {
    if (resetAt == 0) return {};
    const std::time_t t = static_cast<std::time_t>(resetAt);
    std::tm local{};
#if defined(_WIN32)
    if (localtime_s(&local, &t) != 0) return {};
#else
    if (localtime_r(&t, &local) == nullptr) return {};
#endif
    return resetsAtLine(local, pattern, names);
}

} // namespace nexus
