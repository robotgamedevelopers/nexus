// A preloaded library (LD_PRELOAD, Linux) for functional tests of real files: it sees what a test cannot from outside,
// and makes a fault the kernel will not make on demand. Set by the test's environment:
//
//   NEXUS_SHIM_DIR_SYNCS=<file>   each fsync of a directory appends "<dev> <ino>\n" of that directory to <file>
//   NEXUS_SHIM_READDIR_FAIL=1     every readdir fails with EIO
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
#include <unistd.h>

int fsync(int fd) {
    static int (*real)(int);
    if (real == NULL) {
        real = (int (*)(int))dlsym(RTLD_NEXT, "fsync");
    }
    const char* log = getenv("NEXUS_SHIM_DIR_SYNCS");
    struct stat st;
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
