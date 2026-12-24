/* Loaded by the rehearsal's sshd alone (LD_PRELOAD, tests/ssh_rehearsal_nightly_test.cpp). An sshd that is not root can
 * log in only the login it runs as, and that login may have no shell (a CI service login has none): here the names in
 * REHEARSAL_LOGINS (comma separated) are that same login, by user id, with /bin/sh and the home REHEARSAL_HOME. It gives
 * nobody anything the test's own login does not have. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static struct passwd *as_rehearsed(const char *name) {
    static struct passwd pw;
    static char kept[64];
    const char *home = getenv("REHEARSAL_HOME");
    if (home == NULL || strlen(name) >= sizeof kept) return NULL;
    strcpy(kept, name);
    pw.pw_name = kept;
    pw.pw_passwd = (char *)"x";
    pw.pw_uid = getuid();
    pw.pw_gid = getgid();
    pw.pw_gecos = (char *)"made up";
    pw.pw_dir = (char *)home;
    pw.pw_shell = (char *)"/bin/sh";
    return &pw;
}

struct passwd *getpwnam(const char *name) {
    const char *all = getenv("REHEARSAL_LOGINS");
    const size_t n = strlen(name);
    for (const char *p = all; p != NULL && *p != '\0';) {
        const char *end = strchr(p, ',');
        const size_t len = end != NULL ? (size_t)(end - p) : strlen(p);
        if (len == n && strncmp(p, name, n) == 0) return as_rehearsed(name);
        p = end != NULL ? end + 1 : NULL;
    }
    struct passwd *(*real)(const char *);
    *(void **)&real = dlsym(RTLD_NEXT, "getpwnam");
    return real != NULL ? real(name) : NULL;
}
