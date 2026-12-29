// Put into a test's process by dyld (cmake/plain_flush.cmake): fcntl's F_FULLFSYNC is a plain fsync there, and every other
// fcntl is as it was. No program nexus ships links or loads it.
#include <cstdarg>
#include <fcntl.h>
#include <unistd.h>

extern "C" __attribute__((visibility("default"))) long nexus_plain_flushes = 0;

namespace {

int plain_fcntl(int fd, int cmd, ...) {
    if (cmd == F_FULLFSYNC) {
        __atomic_fetch_add(&nexus_plain_flushes, 1, __ATOMIC_RELAXED);
        return ::fsync(fd);
    }
    // Whatever the third argument is, or none, it goes on as fcntl itself would read it.
    va_list rest;
    va_start(rest, cmd);
    void* const argument = va_arg(rest, void*);
    va_end(rest);
    return ::fcntl(fd, cmd, argument);
}

struct Interpose {
    int (*with)(int, int, ...);
    int (*what)(int, int, ...);
};
__attribute__((used, section("__DATA,__interpose"))) const Interpose kFcntl = {plain_fcntl, ::fcntl};

}  // namespace
