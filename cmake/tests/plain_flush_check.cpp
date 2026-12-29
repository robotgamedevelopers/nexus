// plain_flush_check in|out: with the library of cmake/plain_flush.cmake in this process a full flush is counted by it, and
// another fcntl still does its work; without it there is no such library here.
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const bool in = std::strcmp(argv[1], "in") == 0;
    const auto* flushes = static_cast<const long*>(::dlsym(RTLD_DEFAULT, "nexus_plain_flushes"));
    if ((flushes != nullptr) != in) {
        std::fprintf(stderr, "the plain flush is %s this process\n", in ? "not in" : "in");
        return 1;
    }
    char name[] = "/tmp/nexus-plain-flush-XXXXXX";
    const int fd = ::mkstemp(name);
    if (fd < 0) return 1;
    ::unlink(name);
    const long before = in ? *flushes : 0;
    bool good = ::write(fd, "x", 1) == 1 && ::fcntl(fd, F_FULLFSYNC) == 0;
    good = good && (!in || *flushes == before + 1);
    good = good && ::fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 && ::fcntl(fd, F_GETFD) == FD_CLOEXEC;
    ::close(fd);
    if (!good) std::fprintf(stderr, "the flush or another fcntl did not do what it should\n");
    return good ? 0 : 1;
}
