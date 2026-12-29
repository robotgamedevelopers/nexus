#include "reset_words.h"

#include <array>
#include <cstdlib>
#include <ctime>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace nexus::app::drivers {
namespace {

constexpr std::int64_t kDay = 24 * 60 * 60;
// Claude's windows are five hours and a week: a time further off is a misreading.
constexpr std::int64_t kLatest = 32 * kDay;
// A time that has just come, named again: Claude is some seconds behind this clock, and it is not tomorrow's. Tried again
// after a short wait, and so for ten minutes at most.
constexpr std::int64_t kJustPassed = 10 * 60, kAgain = 60;

bool digit(char c) { return c >= '0' && c <= '9'; }
bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
char low(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }

struct Named {
    int month = -1, day = 0, hour = 0, minute = 0;     // month -1: the hour alone
    std::string zone;
};

// One reading of the words from `at` on, each step taking what it knows and leaving the rest.
class Words {
public:
    Words(std::string_view said, std::size_t at) : said_(said), at_(at) {}

    bool spaces() {
        const auto from = at_;
        while (at_ < said_.size() && (said_[at_] == ' ' || (said_[at_] >= '\t' && said_[at_] <= '\r'))) ++at_;
        return at_ > from;
    }
    bool take(std::string_view word) {
        if (said_.size() - at_ < word.size()) return false;
        for (std::size_t i = 0; i < word.size(); ++i) if (low(said_[at_ + i]) != word[i]) return false;
        at_ += word.size();
        return true;
    }
    std::string letters() {
        std::string out;
        while (at_ < said_.size() && letter(said_[at_])) out += low(said_[at_++]);
        return out;
    }
    // One or two digits; -1 for none, or for more.
    int number() {
        int n = 0, digits = 0;
        while (at_ < said_.size() && digit(said_[at_])) {
            if (++digits > 2) return -1;
            n = n * 10 + (said_[at_++] - '0');
        }
        return digits == 0 ? -1 : n;
    }
    char next() const { return at_ < said_.size() ? said_[at_] : '\0'; }
    std::size_t at() const { return at_; }
    void back_to(std::size_t at) { at_ = at; }

private:
    std::string_view said_;
    std::size_t at_;
};

int month_of(const std::string& word) {
    static constexpr std::array<std::string_view, 12> kMonths = {"january", "february", "march", "april", "may", "june",
        "july", "august", "september", "october", "november", "december"};
    if (word.size() < 3) return -1;
    for (std::size_t i = 0; i < kMonths.size(); ++i) if (kMonths[i].substr(0, word.size()) == word) return static_cast<int>(i);
    return -1;
}

// The time named after "resets", with its zone; none when it is not whole.
std::optional<Named> named_at(std::string_view said, std::size_t at) {
    Words w(said, at);
    Named n;
    if (!w.spaces()) return std::nullopt;
    if (const auto here = w.at(); !((w.take("at") || w.take("on")) && w.spaces())) w.back_to(here);
    if (letter(w.next())) {
        n.month = month_of(w.letters());
        (void)w.take(".");
        if (n.month < 0 || !w.spaces()) return std::nullopt;
        n.day = w.number();
        if (n.day < 1 || n.day > 31) return std::nullopt;
        (void)(w.take("st") || w.take("nd") || w.take("rd") || w.take("th"));
        const bool space = w.spaces();
        const bool comma = w.take(",");
        if (!space && !comma) return std::nullopt;
        (void)w.spaces();
        if (const auto here = w.at(); !(w.take("at") && w.spaces())) w.back_to(here);
    }
    const int hour = w.number();
    if (hour < 1 || hour > 12) return std::nullopt;
    if (w.take(":")) {
        const auto from = w.at();
        n.minute = w.number();
        if (w.at() - from != 2 || n.minute < 0 || n.minute > 59) return std::nullopt;
    }
    (void)w.spaces();
    const bool pm = low(w.next()) == 'p';
    if (!pm && low(w.next()) != 'a') return std::nullopt;
    w.back_to(w.at() + 1);
    (void)w.take(".");
    if (!w.take("m") || letter(w.next()) || digit(w.next())) return std::nullopt;
    (void)w.take(".");
    n.hour = hour % 12 + (pm ? 12 : 0);
    (void)w.spaces();
    if (w.take("(")) {
        const auto from = w.at();
        const auto end = said.find(')', from);
        if (end != std::string_view::npos && end > from && end - from <= 64) n.zone = std::string(said.substr(from, end - from));
    }
    return n;
}

bool utc_zone(const std::string& zone) { return zone == "UTC" || zone == "Etc/UTC" || zone == "GMT"; }

std::optional<std::tm> clock_at(std::int64_t seconds, bool utc) {
    const auto t = static_cast<std::time_t>(seconds);
    std::tm out{};
#if defined(_WIN32)
    if ((utc ? ::gmtime_s(&out, &t) : ::localtime_s(&out, &t)) != 0) return std::nullopt;
#else
    if ((utc ? ::gmtime_r(&t, &out) : ::localtime_r(&t, &out)) == nullptr) return std::nullopt;
#endif
    return out;
}

// When the zone's clock reads this; none for a day that its month does not have. Days past a month's end roll over only
// for `rolls`.
std::optional<std::int64_t> when(int year, int month, int day, const Named& n, bool utc, bool rolls) {
    std::tm wall{};
    wall.tm_year = year;
    wall.tm_mon = month;
    wall.tm_mday = day;
    wall.tm_hour = n.hour;
    wall.tm_min = n.minute;
    wall.tm_isdst = -1;     // the zone's own rule, at that time
#if defined(_WIN32)
    const std::time_t at = utc ? ::_mkgmtime(&wall) : std::mktime(&wall);
#else
    const std::time_t at = utc ? ::timegm(&wall) : std::mktime(&wall);
#endif
    if (at == static_cast<std::time_t>(-1)) return std::nullopt;
    if (!rolls && (wall.tm_mon != month || wall.tm_mday != day)) return std::nullopt;
    return static_cast<std::int64_t>(at);
}

} // namespace

std::optional<std::uint64_t> reset_from_words(std::string_view said, std::uint64_t now_ms, const std::string& zone) {
    std::optional<Named> named;
    for (std::size_t at = 0; at + 6 <= said.size() && !named; ++at) {
        if (at > 0 && (letter(said[at - 1]) || digit(said[at - 1]) || said[at - 1] == '_')) continue;
        Words w(said, at);
        if (w.take("resets")) named = named_at(said, w.at());
    }
    if (!named) return std::nullopt;
    if (!named->zone.empty() && !utc_zone(named->zone) && named->zone != zone) return std::nullopt;
    const bool utc = utc_zone(named->zone.empty() ? zone : named->zone);
    const auto now = static_cast<std::int64_t>(now_ms / 1000);
    const auto today = clock_at(now, utc);
    if (!today) return std::nullopt;
    const bool dated = named->month >= 0;
    // The year that puts it nearest after now, with a day's slack for one just passed; an hour alone is today's or tomorrow's.
    for (int i = -1; i <= 1; ++i) {
        const auto at = dated ? when(today->tm_year + i, named->month, named->day, *named, utc, false)
                              : when(today->tm_year, today->tm_mon, today->tm_mday + i, *named, utc, true);
        if (at && *at <= now && *at > now - kJustPassed) return static_cast<std::uint64_t>(now + kAgain);
        if (!at || *at <= (dated ? now - kDay : now)) continue;
        if (*at - now > kLatest || *at <= 0) return std::nullopt;
        return static_cast<std::uint64_t>(*at);
    }
    return std::nullopt;
}

std::string local_zone() {
#if defined(_WIN32)
    return {};
#else
    if (const char* set = std::getenv("TZ"); set != nullptr && *set != '\0') {
        const std::string name = *set == ':' ? set + 1 : set;
        if (name.front() != '/') return name;
    }
    char path[1024];
    const auto n = ::readlink("/etc/localtime", path, sizeof path);
    if (n <= 0) return {};
    const std::string to(path, static_cast<std::size_t>(n));
    const auto at = to.rfind("zoneinfo/");
    return at == std::string::npos ? std::string() : to.substr(at + 9);
#endif
}

} // namespace nexus::app::drivers
