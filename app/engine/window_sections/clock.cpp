#include "app/engine/window_state.h"

namespace nexus::app::engine {

std::optional<WindowCalendar> local_calendar(std::time_t at) {
    std::tm local{};
#if defined(_WIN32)
    if (localtime_s(&local, &at) != 0) return std::nullopt;
#else
    if (localtime_r(&at, &local) == nullptr) return std::nullopt;
#endif
    return WindowCalendar{local.tm_wday, local.tm_mday, local.tm_mon + 1, local.tm_year + 1900,
                          local.tm_hour, local.tm_min, local.tm_sec};
}

namespace window_sections {

std::string clock(const WindowStateInput& in) {
    if (!in.calendar) return "{}";
    const auto& c = *in.calendar;
    return "{\"weekday\":" + std::to_string(c.weekday) + ",\"day\":" + std::to_string(c.day) + ",\"month\":" +
           std::to_string(c.month) + ",\"year\":" + std::to_string(c.year) + ",\"hour\":" + std::to_string(c.hour) +
           ",\"minute\":" + std::to_string(c.minute) + ",\"second\":" + std::to_string(c.second) + "}";
}

}  // namespace window_sections

}  // namespace nexus::app::engine
