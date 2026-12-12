// A live supervisor's own placed build. The server it watches may have swapped to another build.
#pragma once

#include "server/build_manifest.h"

#include <climits>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace nexus::server::supervision {

inline std::string reportedBuild(const std::string& hash, pid_t owner, pid_t job) {
    return job > 0 && owner == job && builds::isHash(hash) ? hash : std::string{};
}

// Only publish under the supervisor directory's exclusive lock. Use a fresh inode each time, so readers
// that opened a previous report can never read the next supervisor's bytes under the previous lock.
// The record lock makes this live status: the kernel drops it on exit, including a crash, and the
// descriptor closes on exec. Nothing on disk alone is evidence. Publication failure simply disables swaps.
class SupervisorBuild {
public:
    SupervisorBuild() = default;
    SupervisorBuild(const SupervisorBuild&) = delete;
    SupervisorBuild& operator=(const SupervisorBuild&) = delete;
    ~SupervisorBuild() { reset(); }

    void reset() {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }

    void publish(const std::string& dir, const std::string& program) {
        const std::string hash = builds::buildOfProgram(program);
        char root[PATH_MAX];
        if (hash.empty() || !::realpath((dir + "/../builds").c_str(), root) ||
            builds::folderOfProgram(program) != std::string(root) + "/" + hash) return;
        const std::string file = dir + "/running-build";
        ::unlink(file.c_str());
        fd_ = ::open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd_ < 0) return;
        struct flock lock{};
        lock.l_type = F_WRLCK;
        lock.l_whence = SEEK_SET;
        if (::write(fd_, hash.data(), hash.size()) != static_cast<ssize_t>(hash.size()) ||
            ::fcntl(fd_, F_SETLK, &lock) < 0) reset();
    }

    static std::string read(const std::string& dir, pid_t job) {
        const int fd = ::open((dir + "/running-build").c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0) return {};
        struct stat st{};
        struct flock lock{};
        lock.l_type = F_RDLCK;
        lock.l_whence = SEEK_SET;
        char hash[64];
        std::string result;
        if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 64 &&
            ::read(fd, hash, sizeof hash) == 64 && ::fcntl(fd, F_GETLK, &lock) == 0 && lock.l_type == F_WRLCK) {
            result = reportedBuild(std::string(hash, sizeof hash), lock.l_pid, job);
        }
        ::close(fd);
        return result;
    }

private:
    int fd_ = -1;
};

} // namespace nexus::server::supervision
