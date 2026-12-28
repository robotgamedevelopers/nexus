// v1.0.80's src/foreground.cpp, less Windows.
#include "foreground.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

#if defined(__APPLE__)
#include <libproc.h>
#include <sys/sysctl.h>
#include <unistd.h>
#else
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace nexus::app::terminals {

int terminal_group_of_stat(std::string_view stat) {
    // pid (comm) state ppid pgrp session tty_nr tpgid ...: after the last ") ", tpgid is the sixth field.
    const std::size_t close = stat.rfind(')');
    if (close == std::string_view::npos) {
        return -1;
    }
    std::string_view rest = stat.substr(close + 1);
    for (int field = 0; field < 6; ++field) {
        const std::size_t start = rest.find_first_not_of(' ');
        if (start == std::string_view::npos) {
            return -1;
        }
        rest = rest.substr(start);
        const std::size_t end = std::min(rest.find(' '), rest.size());
        const std::string_view value = rest.substr(0, end);
        if (field == 5) {
            // A number, -1 (no terminal) included, that fits an int; anything else is not a stat line.
            const bool negative = !value.empty() && value[0] == '-';
            const std::string_view digits = negative ? value.substr(1) : value;
            if (digits.empty() || digits.size() > 9 || digits.find_first_not_of("0123456789") != std::string_view::npos) {
                return -1;
            }
            int n = 0;
            for (char c : digits) {
                n = n * 10 + (c - '0');
            }
            return negative || n == 0 ? -1 : n;
        }
        rest = rest.substr(end);
    }
    return -1;
}

std::string path_of_url(std::string_view url, std::string_view host) {
    constexpr std::string_view scheme = "file://";
    if (url.substr(0, scheme.size()) != scheme) return {};
    url.remove_prefix(scheme.size());
    const std::size_t slash = url.find('/');
    if (slash == std::string_view::npos) return {};
    const std::string_view named = url.substr(0, slash);
    if (!named.empty() && named != "localhost" && named != host) return {};
    std::string out;
    const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                                           : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    for (std::size_t i = slash; i < url.size(); ++i) {
        if (url[i] != '%') {
            out += url[i];
            continue;
        }
        const int high = i + 2 < url.size() ? digit(url[i + 1]) : -1, low = i + 2 < url.size() ? digit(url[i + 2]) : -1;
        if (high < 0 || low < 0 || high + low == 0) return {};
        out += static_cast<char>(high * 16 + low);
        i += 2;
    }
    return out;
}

std::vector<std::string> arguments_of_cmdline(std::string_view cmdline) {
    std::vector<std::string> argv;
    std::size_t at = 0;
    while (at < cmdline.size()) {
        const std::size_t end = std::min(cmdline.find('\0', at), cmdline.size());
        argv.emplace_back(cmdline.substr(at, end - at));
        at = end + 1;
    }
    return argv;
}

namespace {

bool is_program(std::string_view argv0, std::string_view program) {
    const std::size_t slash = argv0.rfind('/');
    return (slash == std::string_view::npos ? argv0 : argv0.substr(slash + 1)) == program;
}

void overwrite(char* bytes, std::size_t size) {
    volatile char* p = bytes;
    for (std::size_t i = 0; i < size; ++i) p[i] = 0;
}

} // namespace

#if defined(__APPLE__)

namespace {

bool process_info(int pid, kinfo_proc* out) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
    size_t size = sizeof(*out);
    std::memset(out, 0, sizeof(*out));
    return sysctl(mib, 4, out, &size, nullptr, 0) == 0 && size == sizeof(*out);
}

} // namespace

int foreground_group(int shell) {
    kinfo_proc info{};
    if (shell <= 0 || !process_info(shell, &info) || info.kp_eproc.e_tpgid <= 0) {
        return -1;
    }
    return info.kp_eproc.e_tpgid;
}

std::vector<std::string> arguments_of(int leader, std::string_view program) {
    if (leader <= 0) {
        return {};
    }
    int argmax = 0;
    size_t size = sizeof(argmax);
    int mib_max[2] = {CTL_KERN, KERN_ARGMAX};
    if (sysctl(mib_max, 2, &argmax, &size, nullptr, 0) != 0 || argmax <= 0)
        return {};
    // KERN_PROCARGS2: argc, the executable's path, padding, then argc arguments, each ended by a NUL, then the
    // environment.
    // Kept between calls, one a thread: it is as large as the system's argument limit.
    static thread_local std::vector<char> buffer;
    if (buffer.size() < static_cast<std::size_t>(argmax))
        buffer.resize(static_cast<std::size_t>(argmax));
    size = buffer.size();
    int mib[3] = {CTL_KERN, KERN_PROCARGS2, leader};
    if (sysctl(mib, 3, buffer.data(), &size, nullptr, 0) != 0 || size < sizeof(int))
        return {};
    // The environment is in it too: nothing of it is left behind.
    struct Wipe {
        char* p;
        std::size_t n;
        ~Wipe() { overwrite(p, n); }
    } wipe{buffer.data(), size};
    int argc = 0;
    std::memcpy(&argc, buffer.data(), sizeof(argc));
    const char* p = buffer.data() + sizeof(argc);
    const char* end = buffer.data() + size;
    while (p < end && *p != 0)
        ++p;                    // the executable's path
    while (p < end && *p == 0)
        ++p;                    // its padding
    std::vector<std::string> argv;
    for (int i = 0; i < argc && p < end; ++i) {
        const char* s = p;
        while (p < end && *p != 0)
            ++p;
        if (i == 0 && !is_program(std::string_view(s, std::size_t(p - s)), program))
            return {};
        argv.emplace_back(s, std::size_t(p - s));
        ++p;
    }
    return argv;
}

std::string directory_of(int leader) {
    proc_vnodepathinfo info{};
    if (leader <= 0 || proc_pidinfo(leader, PROC_PIDVNODEPATHINFO, 0, &info, sizeof info) != static_cast<int>(sizeof info))
        return {};
    const char* path = info.pvi_cdir.vip_path;
    return std::string(path, ::strnlen(path, sizeof info.pvi_cdir.vip_path));
}

#else

std::string directory_of(int leader) {
    if (leader <= 0) return {};
    char path[4097];
    const ssize_t n = ::readlink(("/proc/" + std::to_string(leader) + "/cwd").c_str(), path, sizeof path);
    return n > 0 && n < static_cast<ssize_t>(sizeof path) ? std::string(path, static_cast<std::size_t>(n)) : std::string();
}

namespace {

// The bytes of /proc/<pid>/<what>, up to `limit`: false if it cannot be read.
bool read_proc(int pid, const char* what, std::size_t limit, std::string* out) {
    out->clear();
    const std::string path = "/proc/" + std::to_string(pid) + "/" + what;
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    char buffer[4096];
    struct Wipe {
        char* p;
        std::size_t n;
        ~Wipe() { overwrite(p, n); }
    } wipe{buffer, sizeof buffer};
    while (out->size() < limit) {
        const ssize_t n = ::read(fd, buffer, sizeof buffer);
        if (n == 0) {
            break;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            ::close(fd);
            return false;
        }
        out->append(buffer, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return true;
}

} // namespace

int foreground_group(int shell) {
    std::string stat;
    if (shell <= 0 || !read_proc(shell, "stat", 4096, &stat)) {
        return -1;
    }
    return terminal_group_of_stat(stat);
}

std::vector<std::string> arguments_of(int leader, std::string_view program) {
    std::string cmdline;
    // Its name first, alone: what else it was given is read of `program` only.
    if (leader <= 0 || !read_proc(leader, "cmdline", 4096, &cmdline))
        return {};
    const bool its = is_program(std::string_view(cmdline).substr(0, cmdline.find('\0')), program);
    overwrite(cmdline.data(), cmdline.size());
    cmdline.clear();
    if (!its)
        return {};
    // The system's argument limit is 2 MiB at most on Linux (a quarter of the stack limit, capped): more is never read.
    if (!read_proc(leader, "cmdline", std::size_t(4) << 20, &cmdline)) {
        return {};
    }
    return arguments_of_cmdline(cmdline);
}

#endif

}  // namespace nexus::app::terminals
