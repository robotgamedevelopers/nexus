// v1 ownership times (src/sync/ledger.cpp). Only relative times have a one-week limit.
#pragma once

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace nexus::app::broker {
namespace own_time_detail {

inline std::optional<std::uint64_t> number(std::string_view text) {
    std::uint64_t n = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    if (ec != std::errc{} || end != text.data() + text.size() || text.empty()) return std::nullopt;
    return n;
}

// Days from 1970-01-01 to the civil date y-m-d (Howard Hinnant's days_from_civil).
inline std::int64_t daysFromCivil(std::int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

inline void civilFromDays(std::int64_t z, std::int64_t& y, unsigned& m, unsigned& d) {
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = static_cast<std::int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
}

inline std::optional<std::uint64_t> parse(std::string_view text, std::uint64_t nowMs) {
    constexpr std::uint64_t kMinute = 60 * 1000, kWeek = 7 * 24 * 60 * kMinute;
    if (text.size() >= 3 && text.front() == '+' && (text.back() == 'm' || text.back() == 'h')) {
        const auto n = number(text.substr(1, text.size() - 2));
        if (!n || *n == 0) return std::nullopt;
        const std::uint64_t ms = *n * (text.back() == 'h' ? 60 * kMinute : kMinute);
        if (*n > kWeek || ms > kWeek || nowMs > UINT64_MAX - ms) return std::nullopt;
        return nowMs + ms;
    }
    // 2026-12-01T18:00:00Z
    if (text.size() != 20 || text[4] != '-' || text[7] != '-' || text[10] != 'T' || text[13] != ':' ||
            text[16] != ':' || text[19] != 'Z')
        return std::nullopt;
    const auto y = number(text.substr(0, 4)), mo = number(text.substr(5, 2)), d = number(text.substr(8, 2));
    const auto h = number(text.substr(11, 2)), mi = number(text.substr(14, 2)), s = number(text.substr(17, 2));
    if (!y || !mo || !d || !h || !mi || !s || *mo < 1 || *mo > 12 || *d < 1 || *d > 31 || *h > 23 || *mi > 59 || *s > 59)
        return std::nullopt;
    const std::int64_t days = daysFromCivil(static_cast<std::int64_t>(*y), static_cast<unsigned>(*mo),
                                            static_cast<unsigned>(*d));
    if (days < 0) return std::nullopt;
    // The date must be the one written (no 31 February rolling over).
    std::int64_t cy = 0;
    unsigned cm = 0, cd = 0;
    civilFromDays(days, cy, cm, cd);
    if (cy != static_cast<std::int64_t>(*y) || cm != *mo || cd != *d) return std::nullopt;
    const std::uint64_t ms = (static_cast<std::uint64_t>(days) * 86400 + *h * 3600 + *mi * 60 + *s) * 1000;
    if (ms <= nowMs) return std::nullopt;
    return ms;
}

} // namespace own_time_detail

inline bool own_until(const std::string& raw, std::uint64_t now_ms, std::uint64_t& until_ms) {
    if (raw.size() >= 2 && raw.front() == '+' && (raw[1] == '0' || raw.size() > 8)) return false;
    const auto parsed = own_time_detail::parse(raw, now_ms);
    if (!parsed) return false;
    until_ms = *parsed;
    return true;
}

inline std::string own_time(std::uint64_t ms) {
    if (ms == 0) return "a time not known";
    const std::uint64_t secs = ms / 1000;
    std::int64_t y = 0;
    unsigned m = 0, d = 0;
    own_time_detail::civilFromDays(static_cast<std::int64_t>(secs / 86400), y, m, d);
    const std::uint64_t in = secs % 86400;
    char text[32];
    std::snprintf(text, sizeof text, "%04lld-%02u-%02uT%02llu:%02llu:%02lluZ", static_cast<long long>(y), m, d,
                  static_cast<unsigned long long>(in / 3600), static_cast<unsigned long long>(in / 60 % 60),
                  static_cast<unsigned long long>(in % 60));
    return text;
}

} // namespace nexus::app::broker
