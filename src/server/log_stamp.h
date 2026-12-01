// The time on every line of server.log: the server's own lines and those of every process it starts (the drivers and
// what they run), which write to the same standard error. A server whose standard error is the log file puts a pipe
// in its place, and a process of its own (forked at the start, before any thread) reads it and writes each line to the
// file with the local time it was read before it. Without the time, a log could not say when a driver restarted or a
// turn was cut, nor put those beside a harness's own records. The stamper outlives the server for as long as anything
// it started still writes, so a crash's last words reach the file.
//
// LogStamper is the stamping alone, pure: bytes in, the time given as an argument, stamped bytes out.
#pragma once

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <string_view>

namespace nexus::server {

// "2026-11-30T23:12:05.123-05:00 ": the local time of `local` with `ms` milliseconds, and its offset from UTC in
// seconds (`gmtoff`, east positive).
inline std::string logStamp(const std::tm& local, int ms, long gmtoff) {
    const long minutes = (gmtoff < 0 ? -gmtoff : gmtoff) / 60;
    char out[48];
    std::snprintf(out, sizeof out, "%04d-%02d-%02dT%02d:%02d:%02d.%03d%c%02ld:%02ld ", local.tm_year + 1900,
        local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec, ms, gmtoff < 0 ? '-' : '+',
        minutes / 60, minutes % 60);
    return out;
}

// Puts `stamp` before each line's first byte, as the bytes come: a line read in pieces is stamped once, at its first
// piece (the time it began), and a line still open at the end is written as it is.
class LogStamper {
public:
    std::string feed(std::string_view bytes, const std::string& stamp) {
        std::string out;
        out.reserve(bytes.size() + stamp.size());
        for (const char c : bytes) {
            if (atStart_) {
                out += stamp;
                atStart_ = false;
            }
            out += c;
            if (c == '\n') atStart_ = true;
        }
        return out;
    }

private:
    bool atStart_ = true;
};

} // namespace nexus::server
