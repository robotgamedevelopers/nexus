// A preloaded library (LD_PRELOAD, Linux) for functional tests of real files: it sees what a test cannot from outside,
// and makes a fault the kernel will not make on demand. Set by the test's environment:
//
//   NEXUS_SHIM_DIR_SYNCS=<file>   each fsync of a directory appends "<dev> <ino>\n" of that directory to <file>
//   NEXUS_SHIM_FSYNC_FAIL=file|directory   fail fsync on that kind of descriptor with EIO
//   NEXUS_SHIM_READDIR_FAIL=1     every readdir fails with EIO
//   NEXUS_SHIM_WAITPID_RELEASE=<fifo>  the first waitpid(pid, WNOHANG) writes a line to <fifo> (waiting for its reader)
//                                 and then waits for pid to end before it asks: a child that ends between a caller's
//                                 last look and its waitpid, made on demand
//
// Nothing else is changed: every other call, and these with their variable unset, go to the C library.

#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

int fsync(int fd) {
    static int (*real)(int);
    if (real == NULL) {
        real = (int (*)(int))dlsym(RTLD_NEXT, "fsync");
    }
    const char* log = getenv("NEXUS_SHIM_DIR_SYNCS");
    struct stat st;
    const char* fail = getenv("NEXUS_SHIM_FSYNC_FAIL");
    if (fail != NULL && fstat(fd, &st) == 0 &&
        ((S_ISREG(st.st_mode) && strcmp(fail, "file") == 0) ||
         (S_ISDIR(st.st_mode) && strcmp(fail, "directory") == 0))) {
        errno = EIO;
        return -1;
    }
    if (log != NULL && fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
        const int saved = errno;
        const int out = open(log, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
        if (out >= 0) {
            char line[64];
            const int n = snprintf(line, sizeof line, "%llu %llu\n", (unsigned long long)st.st_dev,
                                   (unsigned long long)st.st_ino);
            if (n > 0 && write(out, line, (size_t)n) != n) {
                // The test reads the file: a short line fails it.
            }
            close(out);
        }
        errno = saved;
    }
    return real(fd);
}

static int readdirFails(void) {
    const char* fail = getenv("NEXUS_SHIM_READDIR_FAIL");
    return fail != NULL && strcmp(fail, "1") == 0;
}

struct dirent* readdir(DIR* d) {
    static struct dirent* (*real)(DIR*);
    if (real == NULL) {
        real = (struct dirent* (*)(DIR*))dlsym(RTLD_NEXT, "readdir");
    }
    if (readdirFails()) {
        errno = EIO;
        return NULL;
    }
    return real(d);
}

struct dirent64* readdir64(DIR* d) {
    static struct dirent64* (*real)(DIR*);
    if (real == NULL) {
        real = (struct dirent64* (*)(DIR*))dlsym(RTLD_NEXT, "readdir64");
    }
    if (readdirFails()) {
        errno = EIO;
        return NULL;
    }
    return real(d);
}

pid_t waitpid(pid_t pid, int* status, int options) {
    static pid_t (*real)(pid_t, int*, int);
    static int released;
    if (real == NULL) {
        real = (pid_t (*)(pid_t, int*, int))dlsym(RTLD_NEXT, "waitpid");
    }
    const char* fifo = getenv("NEXUS_SHIM_WAITPID_RELEASE");
    if (fifo != NULL && !released && pid > 0 && (options & WNOHANG) != 0) {
        released = 1;
        const int fd = open(fifo, O_WRONLY | O_CLOEXEC);
        if (fd >= 0) {
            if (write(fd, "go\n", 3) != 3) {
                // The child reads the line: a short one leaves it waiting, and the test's deadline fails it.
            }
            close(fd);
        }
        siginfo_t info;
        while (waitid(P_PID, (id_t)pid, &info, WEXITED | WNOWAIT) != 0 && errno == EINTR) {
        }
    }
    return real(pid, status, options);
}
