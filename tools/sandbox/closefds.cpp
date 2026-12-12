#include "sandbox.hpp"

#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>

namespace sandbox {

std::string fd_dir() {
#if defined(__APPLE__)
    return "/dev/fd";
#else
    return "/proc/self/fd";
#endif
}

bool close_inherited_fds(const std::string& dir, std::string& err) {
    DIR* d = ::opendir(dir.c_str());
    if (d == nullptr) {
        err = std::strerror(errno);
        return false;
    }
    const int self_fd = ::dirfd(d);
    errno = 0;
    while (struct dirent* ent = ::readdir(d)) {
        const char* name = ent->d_name;
        if (name[0] == '\0' || (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0')))) {
            continue;
        }
        bool digits = true;
        int fd = 0;
        for (const char* p = name; *p != '\0'; ++p) {
            if (*p < '0' || *p > '9') {
                digits = false;
                break;
            }
            fd = fd * 10 + (*p - '0');
            if (fd > 1048576) {
                digits = false;
                break;
            }
        }
        if (!digits || fd <= 2 || fd == self_fd) {
            continue;
        }
        if (::fcntl(fd, F_SETFD, FD_CLOEXEC) != 0 && errno != EBADF) {
            err = "descriptor " + std::to_string(fd) + ": " + std::strerror(errno);
            ::closedir(d);
            return false;
        }
        errno = 0;
    }
    if (errno != 0) {
        err = std::strerror(errno);
        ::closedir(d);
        return false;
    }
    ::closedir(d);
    return true;
}

}  // namespace sandbox
