#include "util.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <limits>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace cairn {

namespace {

ClockFn g_clock_override;

bool is_leap_year(int y) {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

int days_in_month(int y, int m) {
    static const int dm[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m == 2 && is_leap_year(y)) return 29;
    return dm[m - 1];
}

// Howard Hinnant's civil-from-days / days-from-civil (UTC, exact for all years).
int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

void civil_from_days(int64_t z, int& y, unsigned& m, unsigned& d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t y_tmp = static_cast<int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp + (mp < 10 ? 3 : -9);
    y = static_cast<int>(y_tmp + (m <= 2));
}

bool parse_digits(std::string_view s, size_t pos, size_t count, int& out) {
    if (pos + count > s.size()) return false;
    int v = 0;
    for (size_t i = 0; i < count; ++i) {
        char c = s[pos + i];
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
    }
    out = v;
    return true;
}

bool is_shell_safe(std::string_view w) {
    if (w.empty()) return false;
    for (unsigned char c : w) {
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                  c == '_' || c == '.' || c == '/' || c == '=' || c == ':' || c == '@' ||
                  c == '%' || c == '+' || c == ',' || c == '-';
        if (!ok) return false;
    }
    return true;
}

std::string hex2(unsigned int v) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "\\x%02x", v & 0xffU);
    return std::string(buf);
}

std::string uni4(uint32_t cp) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "\\u%04x", cp & 0xffffU);
    return std::string(buf);
}

bool parse_hex4(std::string_view s, size_t pos, uint32_t& out) {
    if (pos + 4 > s.size()) return false;
    uint32_t v = 0;
    for (size_t i = 0; i < 4; ++i) {
        char c = s[pos + i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(10 + c - 'A');
        else return false;
    }
    out = v;
    return true;
}

bool write_all_fd(int fd, const char* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = ::write(fd, data + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        off += static_cast<size_t>(n);
    }
    return true;
}

}  // namespace

TimePoint system_utc_now() {
    auto now = std::chrono::system_clock::now();
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
    int64_t sec = ns / 1000000000LL;
    int32_t nsec = static_cast<int32_t>(ns % 1000000000LL);
    if (nsec < 0) {
        nsec += 1000000000;
        sec -= 1;
    }
    return TimePoint{sec, nsec, false};
}

TimePoint current_utc_now() {
    if (g_clock_override) return g_clock_override();
    return system_utc_now();
}

void set_clock_for_test(ClockFn fn) { g_clock_override = std::move(fn); }
void reset_clock_for_test() { g_clock_override = nullptr; }

std::string format_rfc3339_nano(const TimePoint& t) {
    int64_t days = t.sec >= 0 ? (t.sec / 86400) : ((t.sec - 86399) / 86400);
    int64_t rem = t.sec - days * 86400;
    int hour = static_cast<int>(rem / 3600);
    rem %= 3600;
    int minute = static_cast<int>(rem / 60);
    int second = static_cast<int>(rem % 60);
    int year = 0;
    unsigned month = 0, day = 0;
    civil_from_days(days, year, month, day);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d-%02u-%02uT%02d:%02d:%02d", year, month, day, hour, minute, second);
    std::string out(buf);
    if (t.nsec != 0) {
        char fbuf[16];
        std::snprintf(fbuf, sizeof(fbuf), ".%09d", t.nsec);
        std::string frac(fbuf);
        while (frac.size() > 1 && frac.back() == '0') frac.pop_back();
        out += frac;
    }
    out.push_back('Z');
    return out;
}

bool parse_rfc3339_nano(std::string_view s, TimePoint& out) {
    if (s.size() < 20) return false;
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (!parse_digits(s, 0, 4, year) || s[4] != '-' ||
        !parse_digits(s, 5, 2, month) || s[7] != '-' ||
        !parse_digits(s, 8, 2, day) || (s[10] != 'T' && s[10] != 't') ||
        !parse_digits(s, 11, 2, hour) || s[13] != ':' ||
        !parse_digits(s, 14, 2, minute) || s[16] != ':' ||
        !parse_digits(s, 17, 2, second)) {
        return false;
    }
    if (month < 1 || month > 12 || day < 1 || day > days_in_month(year, month)) return false;
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) return false;

    size_t pos = 19;
    int32_t nsec = 0;
    if (pos < s.size() && s[pos] == '.') {
        ++pos;
        size_t start = pos;
        int32_t scale = 100000000;
        while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') {
            if (scale > 0) {
                nsec += (s[pos] - '0') * scale;
                scale /= 10;
            }
            ++pos;
        }
        if (pos == start || pos - start > 9) return false;
    }

    int tz_offset = 0;
    if (pos >= s.size()) return false;
    if (s[pos] == 'Z' || s[pos] == 'z') {
        ++pos;
    } else if (s[pos] == '+' || s[pos] == '-') {
        int sign = (s[pos] == '+') ? 1 : -1;
        ++pos;
        int tzh = 0, tzm = 0;
        if (!parse_digits(s, pos, 2, tzh) || pos + 2 >= s.size() || s[pos + 2] != ':' ||
            !parse_digits(s, pos + 3, 2, tzm)) {
            return false;
        }
        if (tzh > 23 || tzm > 59) return false;
        tz_offset = sign * (tzh * 3600 + tzm * 60);
        pos += 5;
    } else {
        return false;
    }
    if (pos != s.size()) return false;

    int64_t days = days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
    int64_t sec = days * 86400 + hour * 3600 + minute * 60 + second - tz_offset;
    out = TimePoint{sec, nsec, false};
    return true;
}

bool decode_utf8(std::string_view s, size_t pos, uint32_t& cp, size_t& len) {
    if (pos >= s.size()) {
        cp = 0xFFFD;
        len = 0;
        return false;
    }
    unsigned char c0 = static_cast<unsigned char>(s[pos]);
    if (c0 < 0x80) {
        cp = c0;
        len = 1;
        return true;
    }
    if ((c0 & 0xE0) == 0xC0) {
        if (pos + 1 < s.size()) {
            unsigned char c1 = static_cast<unsigned char>(s[pos + 1]);
            if ((c1 & 0xC0) == 0x80) {
                uint32_t v = (static_cast<uint32_t>(c0 & 0x1F) << 6) | static_cast<uint32_t>(c1 & 0x3F);
                if (v >= 0x80) {
                    cp = v;
                    len = 2;
                    return true;
                }
            }
        }
    } else if ((c0 & 0xF0) == 0xE0) {
        if (pos + 2 < s.size()) {
            unsigned char c1 = static_cast<unsigned char>(s[pos + 1]);
            unsigned char c2 = static_cast<unsigned char>(s[pos + 2]);
            if ((c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80) {
                uint32_t v = (static_cast<uint32_t>(c0 & 0x0F) << 12) |
                             (static_cast<uint32_t>(c1 & 0x3F) << 6) |
                             static_cast<uint32_t>(c2 & 0x3F);
                if (v >= 0x800 && !(v >= 0xD800 && v <= 0xDFFF)) {
                    cp = v;
                    len = 3;
                    return true;
                }
            }
        }
    } else if ((c0 & 0xF8) == 0xF0) {
        if (pos + 3 < s.size()) {
            unsigned char c1 = static_cast<unsigned char>(s[pos + 1]);
            unsigned char c2 = static_cast<unsigned char>(s[pos + 2]);
            unsigned char c3 = static_cast<unsigned char>(s[pos + 3]);
            if ((c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80 && (c3 & 0xC0) == 0x80) {
                uint32_t v = (static_cast<uint32_t>(c0 & 0x07) << 18) |
                             (static_cast<uint32_t>(c1 & 0x3F) << 12) |
                             (static_cast<uint32_t>(c2 & 0x3F) << 6) |
                             static_cast<uint32_t>(c3 & 0x3F);
                if (v >= 0x10000 && v <= 0x10FFFF) {
                    cp = v;
                    len = 4;
                    return true;
                }
            }
        }
    }
    cp = 0xFFFD;
    len = 1;
    return false;
}

void encode_utf8(uint32_t cp, std::string& out) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

int bad_utf8(std::string_view s) {
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = 0;
        size_t n = 0;
        if (!decode_utf8(s, i, cp, n)) return static_cast<int>(i);
        i += n;
    }
    return -1;
}

bool valid_utf8(std::string_view s) { return bad_utf8(s) < 0; }

bool is_unicode_space(uint32_t cp) {
    if (cp == ' ' || cp == '\t' || cp == '\n' || cp == '\v' || cp == '\f' || cp == '\r') return true;
    if (cp == 0x0085 || cp == 0x00A0 || cp == 0x1680) return true;
    if (cp >= 0x2000 && cp <= 0x200A) return true;
    if (cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000) return true;
    return false;
}

bool is_unicode_control(uint32_t cp) {
    return (cp <= 0x1F) || (cp >= 0x7F && cp <= 0x9F);
}

bool is_unicode_letter(uint32_t cp) {
    if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) return true;
    if (cp == 0x00AA || cp == 0x00B5 || cp == 0x00BA) return true;
    if ((cp >= 0x00C0 && cp <= 0x00D6) || (cp >= 0x00D8 && cp <= 0x00F6) || (cp >= 0x00F8 && cp <= 0x02C1)) return true;
    if (cp >= 0x0370 && cp <= 0x03FF) {
        return cp != 0x037E && cp != 0x0387;
    }
    if (cp >= 0x0400 && cp <= 0x052F) return true;
    if (cp >= 0x1E00 && cp <= 0x1EFF) return true;
    if (cp >= 0x4E00 && cp <= 0x9FFF) return true;
    return false;
}

bool is_unicode_digit(uint32_t cp) {
    return cp >= '0' && cp <= '9';
}

uint32_t to_lower_unicode(uint32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if ((cp >= 0x00C0 && cp <= 0x00D6) || (cp >= 0x00D8 && cp <= 0x00DE)) return cp + 32;
    if (cp >= 0x0391 && cp <= 0x03A1) return cp + 32;
    if (cp >= 0x03A3 && cp <= 0x03AB) return cp + 32;
    if (cp >= 0x0410 && cp <= 0x042F) return cp + 32;
    return cp;
}

std::string esc(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = 0;
        size_t n = 0;
        bool ok = decode_utf8(s, i, cp, n);
        if (!ok) {
            out += hex2(static_cast<unsigned char>(s[i]));
        } else if (cp < 0x80 && is_unicode_control(cp)) {
            out += hex2(cp);
        } else if (is_unicode_control(cp) || cp == 0x2028 || cp == 0x2029) {
            out += uni4(cp);
        } else {
            out.append(s.data() + i, n);
        }
        i += n;
    }
    return out;
}

std::string field(std::string_view s) {
    std::string e = esc(s);
    std::string out;
    out.reserve(e.size());
    for (size_t i = 0; i < e.size();) {
        uint32_t cp = 0;
        size_t n = 0;
        decode_utf8(e, i, cp, n);
        if (cp != '=' && !is_unicode_space(cp)) {
            out.append(e.data() + i, n);
        } else if (cp < 0x80) {
            out += hex2(cp);
        } else {
            out += uni4(cp);
        }
        i += n;
    }
    return out;
}

std::string dash(std::string_view s) {
    return s.empty() ? "-" : field(s);
}

std::string quote_go(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = 0;
        size_t n = 0;
        bool ok = decode_utf8(s, i, cp, n);
        if (!ok) {
            out += hex2(static_cast<unsigned char>(s[i]));
            i += 1;
            continue;
        }
        switch (cp) {
            case '\\': out += "\\\\"; break;
            case '"':  out += "\\\""; break;
            case '\a': out += "\\a"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\v': out += "\\v"; break;
            default:
                if (cp < 0x20 || cp == 0x7F) {
                    out += hex2(cp);
                } else if (is_unicode_control(cp)) {
                    out += uni4(cp);
                } else {
                    out.append(s.data() + i, n);
                }
                break;
        }
        i += n;
    }
    out.push_back('"');
    return out;
}

std::string shell_join(const std::vector<std::string>& words) {
    std::string out;
    for (size_t i = 0; i < words.size(); ++i) {
        if (i > 0) out.push_back(' ');
        const std::string& w = words[i];
        if (is_shell_safe(w)) {
            out += w;
        } else {
            out.push_back('\'');
            for (char c : w) {
                if (c == '\'') out += "'\\''";
                else out.push_back(c);
            }
            out.push_back('\'');
        }
    }
    return out;
}

std::string command_remedy(const std::string& verb, const std::vector<std::string>& words) {
    std::vector<std::string> all;
    all.reserve(words.size() + 2);
    all.push_back("nova-cairn");
    all.push_back(verb);
    all.insert(all.end(), words.begin(), words.end());
    return shell_join(all);
}

std::string line_cmd(const std::string& name, int n) {
    return shell_join({"sed", "-n", std::to_string(n) + "p", name});
}

void say(std::ostream& w, const std::string& head, const std::string& why, const std::string& remedy) {
    w << head << ": " << esc(why) << "; run: " << esc(remedy) << "\n";
}

int refused(std::ostream& w, const std::string& verb, const std::string& why, const std::string& remedy) {
    std::string rem = remedy.empty() ? ("nova-cairn " + verb + " -h") : remedy;
    say(w, "nova-cairn " + verb, why, rem);
    return 2;
}

void more_line(std::ostream& w, const std::string& head, const std::string& kind, int shown, int total, const std::string& flag) {
    w << head << " MORE kind=" << kind << " shown=" << shown << " total=" << total
      << " " << flag << " <n> raises the ceiling, " << flag << " 0 prints all\n";
}

std::string lf(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r') {
            out.push_back('\n');
            if (i + 1 < s.size() && s[i + 1] == '\n') ++i;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

std::string truncate_utf8(std::string_view s, size_t max_bytes) {
    if (s.size() <= max_bytes) return std::string(s);
    size_t n = max_bytes;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    std::string out(s.data(), n);
    out += "\xe2\x80\xa6";  // …
    return out;
}

std::string trim_space(std::string_view s) {
    size_t b = 0;
    while (b < s.size()) {
        uint32_t cp = 0;
        size_t n = 0;
        if (decode_utf8(s, b, cp, n) && is_unicode_space(cp)) b += n;
        else break;
    }
    size_t e = s.size();
    while (e > b) {
        size_t prev = e - 1;
        while (prev > b && (static_cast<unsigned char>(s[prev]) & 0xC0) == 0x80) --prev;
        uint32_t cp = 0;
        size_t n = 0;
        if (decode_utf8(s, prev, cp, n) && prev + n == e && is_unicode_space(cp)) e = prev;
        else break;
    }
    return std::string(s.substr(b, e - b));
}

std::string trim_left(std::string_view s, char c) {
    size_t b = 0;
    while (b < s.size() && s[b] == c) ++b;
    return std::string(s.substr(b));
}

std::string trim_char(std::string_view s, char c) {
    size_t b = 0, e = s.size();
    while (b < e && s[b] == c) ++b;
    while (e > b && s[e - 1] == c) --e;
    return std::string(s.substr(b, e - b));
}

std::vector<std::string> split_lines(std::string_view s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        size_t nl = s.find('\n', start);
        if (nl == std::string_view::npos) {
            out.emplace_back(s.substr(start));
            break;
        }
        out.emplace_back(s.substr(start, nl - start));
        start = nl + 1;
    }
    return out;
}

std::vector<std::string> split_fields_ws(std::string_view s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        uint32_t cp = 0;
        size_t n = 0;
        if (decode_utf8(s, i, cp, n) && is_unicode_space(cp)) {
            i += n;
            continue;
        }
        size_t start = i;
        while (i < s.size()) {
            if (decode_utf8(s, i, cp, n) && is_unicode_space(cp)) break;
            i += n;
        }
        out.emplace_back(s.substr(start, i - start));
    }
    return out;
}

bool starts_with(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

bool ends_with(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

std::string path_clean(std::string_view p) {
    if (p.empty()) return ".";
    bool rooted = (p[0] == '/');
    std::vector<std::string> parts;
    size_t i = 0;
    while (i < p.size()) {
        while (i < p.size() && p[i] == '/') ++i;
        if (i >= p.size()) break;
        size_t j = i;
        while (j < p.size() && p[j] != '/') ++j;
        std::string_view seg = p.substr(i, j - i);
        if (seg == ".") {
            // skip
        } else if (seg == "..") {
            if (!parts.empty() && parts.back() != "..") {
                parts.pop_back();
            } else if (!rooted) {
                parts.emplace_back("..");
            }
        } else {
            parts.emplace_back(seg);
        }
        i = j;
    }
    std::string out;
    if (rooted) out.push_back('/');
    for (size_t k = 0; k < parts.size(); ++k) {
        if (k > 0) out.push_back('/');
        out += parts[k];
    }
    if (out.empty()) return rooted ? "/" : ".";
    return out;
}

std::string path_join(std::string_view a, std::string_view b) {
    if (a.empty() && b.empty()) return "";
    if (a.empty()) return path_clean(b);
    if (b.empty()) return path_clean(a);
    std::string combined;
    combined.reserve(a.size() + 1 + b.size());
    combined.append(a);
    combined.push_back('/');
    combined.append(b);
    return path_clean(combined);
}

std::string path_join3(std::string_view a, std::string_view b, std::string_view c) {
    return path_join(path_join(a, b), c);
}

std::string path_dir(std::string_view p) {
    if (p.empty()) return ".";
    size_t slash = p.rfind('/');
    if (slash == std::string_view::npos) return ".";
    return path_clean(p.substr(0, slash + 1));
}

std::string path_base(std::string_view p) {
    if (p.empty()) return ".";
    while (p.size() > 1 && p.back() == '/') p.remove_suffix(1);
    if (p == "/") return "/";
    size_t slash = p.rfind('/');
    if (slash == std::string_view::npos) return std::string(p);
    return std::string(p.substr(slash + 1));
}

bool path_is_abs(std::string_view p) {
    return !p.empty() && p[0] == '/';
}

bool fs_valid_path(std::string_view name) {
    if (name.empty()) return false;
    if (name == ".") return true;
    if (name.front() == '/' || name.back() == '/') return false;
    size_t start = 0;
    while (start <= name.size()) {
        size_t slash = name.find('/', start);
        std::string_view elem = (slash == std::string_view::npos) ? name.substr(start) : name.substr(start, slash - start);
        if (elem.empty() || elem == "." || elem == "..") return false;
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
    return true;
}

namespace {

bool match_chunk(std::string_view chunk, std::string_view s, std::string_view& rest, bool& bad_pattern) {
    size_t ci = 0, si = 0;
    while (ci < chunk.size()) {
        if (si >= s.size()) return false;
        char c = chunk[ci];
        if (c == '[') {
            uint32_t r = 0;
            size_t rn = 0;
            decode_utf8(s, si, r, rn);
            if (r == '/') return false;
            ++ci;
            bool negated = false;
            if (ci < chunk.size() && chunk[ci] == '^') {
                negated = true;
                ++ci;
            }
            bool matched = false;
            int nrange = 0;
            while (true) {
                if (ci < chunk.size() && chunk[ci] == ']' && nrange > 0) {
                    ++ci;
                    break;
                }
                if (ci >= chunk.size()) {
                    bad_pattern = true;
                    return false;
                }
                auto get_esc = [&](uint32_t& out_cp) -> bool {
                    if (ci >= chunk.size() || chunk[ci] == '-' || chunk[ci] == ']') {
                        bad_pattern = true;
                        return false;
                    }
                    if (chunk[ci] == '\\') {
                        ++ci;
                        if (ci >= chunk.size()) {
                            bad_pattern = true;
                            return false;
                        }
                    }
                    size_t n = 0;
                    decode_utf8(chunk, ci, out_cp, n);
                    ci += n;
                    return true;
                };
                uint32_t lo = 0;
                if (!get_esc(lo)) return false;
                uint32_t hi = lo;
                if (ci < chunk.size() && chunk[ci] == '-') {
                    ++ci;
                    if (!get_esc(hi)) return false;
                }
                if (lo <= r && r <= hi) matched = true;
                ++nrange;
            }
            if (matched == negated) return false;
            si += rn;
        } else if (c == '?') {
            if (s[si] == '/') return false;
            uint32_t r = 0;
            size_t rn = 0;
            decode_utf8(s, si, r, rn);
            si += rn;
            ++ci;
        } else if (c == '\\') {
            ++ci;
            if (ci >= chunk.size()) {
                bad_pattern = true;
                return false;
            }
            if (chunk[ci] != s[si]) return false;
            ++ci;
            ++si;
        } else {
            if (c != s[si]) return false;
            ++ci;
            ++si;
        }
    }
    rest = s.substr(si);
    return true;
}

bool scan_chunk(std::string_view pattern, bool& star, std::string_view& chunk, std::string_view& rest) {
    star = false;
    size_t i = 0;
    while (i < pattern.size() && pattern[i] == '*') {
        star = true;
        ++i;
    }
    bool inrange = false;
    size_t start = i;
    while (i < pattern.size()) {
        if (pattern[i] == '\\') {
            if (i + 1 < pattern.size()) i += 2;
            else {
                ++i;
                break;
            }
            continue;
        }
        if (pattern[i] == '[') {
            inrange = true;
        } else if (pattern[i] == ']') {
            inrange = false;
        } else if (pattern[i] == '*' && !inrange) {
            break;
        }
        ++i;
    }
    chunk = pattern.substr(start, i - start);
    rest = pattern.substr(i);
    return true;
}

bool validate_chunk_syntax(std::string_view chunk) {
    size_t ci = 0;
    while (ci < chunk.size()) {
        if (chunk[ci] == '\\') {
            ++ci;
            if (ci >= chunk.size()) return false;
            ++ci;
        } else if (chunk[ci] == '[') {
            ++ci;
            if (ci < chunk.size() && chunk[ci] == '^') ++ci;
            int nrange = 0;
            bool closed = false;
            while (ci < chunk.size()) {
                if (chunk[ci] == ']' && nrange > 0) {
                    ++ci;
                    closed = true;
                    break;
                }
                if (chunk[ci] == '-' || chunk[ci] == ']') return false;
                if (chunk[ci] == '\\') {
                    ++ci;
                    if (ci >= chunk.size()) return false;
                }
                uint32_t cp = 0;
                size_t n = 0;
                decode_utf8(chunk, ci, cp, n);
                ci += n;
                if (ci < chunk.size() && chunk[ci] == '-') {
                    ++ci;
                    if (ci >= chunk.size() || chunk[ci] == '-' || chunk[ci] == ']') return false;
                    if (chunk[ci] == '\\') {
                        ++ci;
                        if (ci >= chunk.size()) return false;
                    }
                    decode_utf8(chunk, ci, cp, n);
                    ci += n;
                }
                ++nrange;
            }
            if (!closed) return false;
        } else {
            ++ci;
        }
    }
    return true;
}

}  // namespace

bool path_match(std::string_view pattern, std::string_view name, bool& bad_pattern) {
    bad_pattern = false;
    // Validate whole pattern syntax up front so malformed patterns always set bad_pattern.
    {
        std::string_view p = pattern;
        while (!p.empty()) {
            bool star = false;
            std::string_view chunk, rest;
            scan_chunk(p, star, chunk, rest);
            if (!validate_chunk_syntax(chunk)) {
                bad_pattern = true;
                return false;
            }
            p = rest;
        }
    }
    while (!pattern.empty()) {
        bool star = false;
        std::string_view chunk, rest_pat;
        scan_chunk(pattern, star, chunk, rest_pat);
        if (star && chunk.empty()) {
            return name.find('/') == std::string_view::npos;
        }
        std::string_view t;
        bool ok = match_chunk(chunk, name, t, bad_pattern);
        if (bad_pattern) return false;
        if (ok && (t.empty() || !rest_pat.empty())) {
            pattern = rest_pat;
            name = t;
            continue;
        }
        if (star) {
            for (size_t i = 0; i < name.size() && name[i] != '/'; ++i) {
                std::string_view t2;
                bool ok2 = match_chunk(chunk, name.substr(i + 1), t2, bad_pattern);
                if (bad_pattern) return false;
                if (ok2) {
                    if (rest_pat.empty() && !t2.empty()) continue;
                    pattern = rest_pat;
                    name = t2;
                    ok = true;
                    break;
                }
            }
            if (ok) continue;
        }
        return false;
    }
    return name.empty();
}

bool bad_glob(std::string_view pattern) {
    bool bad = false;
    (void)path_match(pattern, "", bad);
    return bad;
}

// --- Strict JSON parser & serializer ---
namespace {

class JsonParser {
public:
    explicit JsonParser(std::string_view s) : s_(s) {}

    bool parse(JsonValue& out, std::string& err) {
        skip_ws();
        if (!parse_value(out, err, 0)) return false;
        skip_ws();
        if (pos_ != s_.size()) {
            err = "trailing characters after JSON value";
            return false;
        }
        return true;
    }

private:
    std::string_view s_;
    size_t pos_ = 0;

    void skip_ws() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r')) {
            ++pos_;
        }
    }

    bool parse_value(JsonValue& out, std::string& err, int depth) {
        if (depth > 128) {
            err = "JSON nesting too deep";
            return false;
        }
        skip_ws();
        if (pos_ >= s_.size()) {
            err = "unexpected end of JSON";
            return false;
        }
        char c = s_[pos_];
        if (c == '{') return parse_object(out, err, depth + 1);
        if (c == '[') return parse_array(out, err, depth + 1);
        if (c == '"') {
            out = JsonValue{};
            out.type = JsonValue::String;
            return parse_string(out.sval, err);
        }
        if (c == 't') return parse_literal("true", JsonValue::Bool, true, out, err);
        if (c == 'f') return parse_literal("false", JsonValue::Bool, false, out, err);
        if (c == 'n') return parse_literal("null", JsonValue::Null, false, out, err);
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out, err);
        err = "unexpected character in JSON";
        return false;
    }

    bool parse_literal(std::string_view lit, JsonValue::Type t, bool bval, JsonValue& out, std::string& err) {
        if (s_.substr(pos_, lit.size()) != lit) {
            err = "invalid literal";
            return false;
        }
        pos_ += lit.size();
        out = JsonValue{};
        out.type = t;
        out.bval = bval;
        return true;
    }

    bool parse_string(std::string& out, std::string& err) {
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            err = "expected '\"'";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            unsigned char c = static_cast<unsigned char>(s_[pos_]);
            if (c == '"') {
                ++pos_;
                return true;
            }
            if (c < 0x20) {
                err = "control character in JSON string";
                return false;
            }
            if (c == '\\') {
                ++pos_;
                if (pos_ >= s_.size()) {
                    err = "unterminated escape in JSON string";
                    return false;
                }
                char e = s_[pos_++];
                switch (e) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        uint32_t u1 = 0;
                        if (!parse_hex4(s_, pos_, u1)) {
                            err = "invalid \\u escape";
                            return false;
                        }
                        pos_ += 4;
                        if (u1 >= 0xD800 && u1 <= 0xDBFF) {
                            if (pos_ + 6 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                                uint32_t u2 = 0;
                                if (parse_hex4(s_, pos_ + 2, u2) && u2 >= 0xDC00 && u2 <= 0xDFFF) {
                                    pos_ += 6;
                                    uint32_t cp = 0x10000 + ((u1 - 0xD800) << 10) + (u2 - 0xDC00);
                                    encode_utf8(cp, out);
                                    break;
                                }
                            }
                            encode_utf8(0xFFFD, out);
                        } else if (u1 >= 0xDC00 && u1 <= 0xDFFF) {
                            encode_utf8(0xFFFD, out);
                        } else {
                            encode_utf8(u1, out);
                        }
                        break;
                    }
                    default:
                        err = "invalid escape character";
                        return false;
                }
            } else {
                out.push_back(static_cast<char>(c));
                ++pos_;
            }
        }
        err = "unterminated JSON string";
        return false;
    }

    bool parse_number(JsonValue& out, std::string& err) {
        size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) {
            err = "invalid number";
            return false;
        }
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        } else {
            err = "invalid number";
            return false;
        }
        bool is_float = false;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                err = "invalid fraction in number";
                return false;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                err = "invalid exponent in number";
                return false;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        std::string num_str(s_.substr(start, pos_ - start));
        out = JsonValue{};
        if (!is_float) {
            char* endp = nullptr;
            errno = 0;
            long long v = std::strtoll(num_str.c_str(), &endp, 10);
            if (errno == 0 && endp && *endp == '\0') {
                out.type = JsonValue::Int;
                out.ival = static_cast<int64_t>(v);
                out.dval = static_cast<double>(v);
                return true;
            }
        }
        char* endp = nullptr;
        errno = 0;
        double d = std::strtod(num_str.c_str(), &endp);
        if (errno != 0 || !endp || *endp != '\0' || !std::isfinite(d)) {
            err = "number out of range";
            return false;
        }
        out.type = JsonValue::Double;
        out.dval = d;
        return true;
    }

    bool parse_array(JsonValue& out, std::string& err, int depth) {
        ++pos_;  // '['
        out = JsonValue{};
        out.type = JsonValue::Array;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (true) {
            JsonValue elem;
            if (!parse_value(elem, err, depth)) return false;
            out.arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= s_.size()) {
                err = "unterminated array";
                return false;
            }
            if (s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            if (s_[pos_] != ',') {
                err = "expected ',' or ']' in array";
                return false;
            }
            ++pos_;
        }
    }

    bool parse_object(JsonValue& out, std::string& err, int depth) {
        ++pos_;  // '{'
        out = JsonValue{};
        out.type = JsonValue::Object;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (true) {
            skip_ws();
            std::string key;
            if (!parse_string(key, err)) return false;
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                err = "expected ':' after object key";
                return false;
            }
            ++pos_;
            JsonValue val;
            if (!parse_value(val, err, depth)) return false;
            out.obj[std::move(key)] = std::move(val);
            skip_ws();
            if (pos_ >= s_.size()) {
                err = "unterminated object";
                return false;
            }
            if (s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            if (s_[pos_] != ',') {
                err = "expected ',' or '}' in object";
                return false;
            }
            ++pos_;
        }
    }
};

}  // namespace

bool json_parse(std::string_view raw, JsonValue& out, std::string& err) {
    JsonParser p(raw);
    return p.parse(out, err);
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = 0;
        size_t n = 0;
        bool ok = decode_utf8(s, i, cp, n);
        if (!ok) {
            out += "\\ufffd";
            i += 1;
            continue;
        }
        switch (cp) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '<':  out += "\\u003c"; break;
            case '>':  out += "\\u003e"; break;
            case '&':  out += "\\u0026"; break;
            default:
                if (cp < 0x20 || cp == 0x2028 || cp == 0x2029) {
                    out += uni4(cp);
                } else {
                    out.append(s.data() + i, n);
                }
                break;
        }
        i += n;
    }
    out.push_back('"');
    return out;
}

std::string json_object(const std::vector<std::pair<std::string, std::string>>& kvs) {
    std::string out;
    out.push_back('{');
    for (size_t i = 0; i < kvs.size(); ++i) {
        if (i > 0) out.push_back(',');
        out += json_escape(kvs[i].first);
        out.push_back(':');
        out += json_escape(kvs[i].second);
    }
    out.push_back('}');
    return out;
}

// --- POSIX filesystem helpers ---

bool is_regular_file(const std::string& path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool is_directory(const std::string& path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool path_exists(const std::string& path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0;
}

bool read_file_all(const std::string& path, std::string& out, std::string& err, size_t max_bytes, bool* over_cap) {
    if (over_cap) *over_cap = false;
    out.clear();
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        err = std::strerror(errno);
        return false;
    }
    char buf[8192];
    while (true) {
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            err = std::strerror(errno);
            ::close(fd);
            return false;
        }
        if (n == 0) break;
        out.append(buf, static_cast<size_t>(n));
        if (max_bytes > 0 && out.size() > max_bytes) {
            if (over_cap) *over_cap = true;
            ::close(fd);
            return false;
        }
    }
    ::close(fd);
    return true;
}

bool sync_dir(const std::string& dir, std::string& err) {
    int fd = ::open(dir.c_str(), O_RDONLY);
    if (fd < 0) {
        err = std::strerror(errno);
        return false;
    }
    int r = ::fsync(fd);
    int saved = errno;
    int cr = ::close(fd);
    if (r != 0) {
        // EINVAL/EROFS on some virtual filesystems means directory fsync is unsupported; treat real errors as errors.
        if (saved != EINVAL && saved != EROFS) {
            err = std::strerror(saved);
            return false;
        }
    }
    if (cr != 0) {
        err = std::strerror(errno);
        return false;
    }
    return true;
}

bool mkdir_synced(const std::string& dir, std::string& err) {
    if (is_directory(dir)) return true;
    std::string parent = path_dir(dir);
    if (parent != dir) {
        if (!mkdir_synced(parent, err)) return false;
    }
    if (::mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST) {
        err = std::strerror(errno);
        return false;
    }
    return sync_dir(parent, err);
}

bool write_new_file(const std::string& name, const std::string& data, bool& existed, std::string& err) {
    existed = false;
    std::string dir = path_dir(name);
    if (!mkdir_synced(dir, err)) return false;
    std::string tmpl = path_join(dir, path_base(name) + ".XXXXXX.tmp");
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    // mkstemps takes suffix length 4 (".tmp")
    int fd = ::mkstemps(buf.data(), 4);
    if (fd < 0) {
        err = std::strerror(errno);
        return false;
    }
    std::string tmp_name(buf.data());
    bool ok = write_all_fd(fd, data.data(), data.size());
    if (!ok) err = std::strerror(errno);
    if (ok && ::fsync(fd) != 0) {
        err = std::strerror(errno);
        ok = false;
    }
    if (::close(fd) != 0 && ok) {
        err = std::strerror(errno);
        ok = false;
    }
    if (ok && ::chmod(tmp_name.c_str(), 0644) != 0) {
        err = std::strerror(errno);
        ok = false;
    }
    if (ok) {
        if (::link(tmp_name.c_str(), name.c_str()) != 0) {
            if (errno == EEXIST) existed = true;
            err = std::strerror(errno);
            ok = false;
        }
    }
    ::unlink(tmp_name.c_str());
    if (!ok) return false;
    return sync_dir(dir, err);
}

bool append_line_synced(const std::string& name, const std::string& line, std::string& err) {
    std::string dir = path_dir(name);
    if (!mkdir_synced(dir, err)) return false;
    int fd = ::open(name.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        err = std::strerror(errno);
        return false;
    }
    std::string payload = line + "\n";
    bool ok = write_all_fd(fd, payload.data(), payload.size());
    if (!ok) err = std::strerror(errno);
    if (ok && ::fsync(fd) != 0) {
        err = std::strerror(errno);
        ok = false;
    }
    if (::close(fd) != 0 && ok) {
        err = std::strerror(errno);
        ok = false;
    }
    if (!ok) return false;
    return sync_dir(dir, err);
}

// --- FlagParser ---

void FlagParser::add_string(const std::string& name, std::string* dst, const std::string& def, const std::string& usage) {
    *dst = def;
    specs_.push_back(FlagSpec{FlagSpec::String, name, usage, dst, nullptr, nullptr, nullptr, false});
}

void FlagParser::add_int(const std::string& name, int* dst, int def, const std::string& usage) {
    *dst = def;
    specs_.push_back(FlagSpec{FlagSpec::Int, name, usage, nullptr, dst, nullptr, nullptr, false});
}

void FlagParser::add_bool(const std::string& name, bool* dst, bool def, const std::string& usage) {
    *dst = def;
    specs_.push_back(FlagSpec{FlagSpec::Bool, name, usage, nullptr, nullptr, dst, nullptr, false});
}

void FlagParser::add_multi(const std::string& name, std::vector<std::string>* dst, const std::string& usage) {
    specs_.push_back(FlagSpec{FlagSpec::Multi, name, usage, nullptr, nullptr, nullptr, dst, false});
}

FlagSpec* FlagParser::find(const std::string& name) {
    for (auto& s : specs_) {
        if (s.name == name) return &s;
    }
    return nullptr;
}

const FlagSpec* FlagParser::find(const std::string& name) const {
    for (const auto& s : specs_) {
        if (s.name == name) return &s;
    }
    return nullptr;
}

bool FlagParser::given(const std::string& name) const {
    const FlagSpec* s = find(name);
    return s && s->given;
}

int FlagParser::parse(const std::string& verb, const std::vector<std::string>& args,
                      std::ostream& stdout_os, std::ostream& stderr_os,
                      const std::function<void(std::ostream&, const std::string&)>& help_fn) {
    pos_.clear();
    size_t i = 0;
    while (i < args.size()) {
        const std::string& arg = args[i];
        if (arg == "--") {
            for (size_t j = i + 1; j < args.size(); ++j) pos_.push_back(args[j]);
            break;
        }
        if (arg == "-" || arg.empty() || arg[0] != '-') {
            pos_.push_back(arg);
            ++i;
            continue;
        }
        size_t num_minuses = 1;
        if (arg.size() >= 2 && arg[1] == '-') num_minuses = 2;
        std::string name = arg.substr(num_minuses);
        if (name.empty() || name[0] == '-' || name[0] == '=') {
            return refused(stderr_os, verb, "bad flag syntax: " + arg, "");
        }
        bool has_val = false;
        std::string val;
        size_t eq = name.find('=');
        if (eq != std::string::npos) {
            val = name.substr(eq + 1);
            name = name.substr(0, eq);
            has_val = true;
        }
        if (name == "h" || name == "help") {
            help_fn(stdout_os, verb);
            return 0;
        }
        FlagSpec* sp = find(name);
        if (!sp) {
            return refused(stderr_os, verb, "unknown flag --" + name + " for " + verb, "");
        }
        ++i;
        if (sp->kind == FlagSpec::Bool) {
            if (!has_val) {
                *sp->bval = true;
            } else {
                if (val == "1" || val == "t" || val == "T" || val == "true" || val == "TRUE" || val == "True") {
                    *sp->bval = true;
                } else if (val == "0" || val == "f" || val == "F" || val == "false" || val == "FALSE" || val == "False") {
                    *sp->bval = false;
                } else {
                    std::string why = "--" + name + " does not take " + quote_go(val) + ": it wants " + sp->usage;
                    return refused(stderr_os, verb, why, "");
                }
            }
            sp->given = true;
            continue;
        }
        if (!has_val) {
            if (i >= args.size()) {
                return refused(stderr_os, verb, "--" + name + " needs a value", "");
            }
            val = args[i++];
        }
        if (sp->kind == FlagSpec::String) {
            *sp->sval = val;
        } else if (sp->kind == FlagSpec::Multi) {
            sp->mval->push_back(val);
        } else if (sp->kind == FlagSpec::Int) {
            char* endp = nullptr;
            errno = 0;
            long long parsed = std::strtoll(val.c_str(), &endp, 0);
            if (val.empty() || errno != 0 || !endp || *endp != '\0' ||
                parsed < std::numeric_limits<int>::min() || parsed > std::numeric_limits<int>::max()) {
                std::string why = "--" + name + " does not take " + quote_go(val) + ": it wants " + sp->usage;
                return refused(stderr_os, verb, why, "");
            }
            *sp->ival = static_cast<int>(parsed);
        }
        sp->given = true;
    }
    return -1;
}

}  // namespace cairn
