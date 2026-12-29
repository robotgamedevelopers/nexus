// Preloaded into the test's own sshd-session (git_host_fixture.h) where the tests' login has no shell, as a build
// machine's has not: sshd runs a key's command by the login's shell.
#include <dlfcn.h>
#include <pwd.h>

namespace {
struct passwd* with_shell(struct passwd* pw) {
    static char shell[] = "/bin/sh";
    if (pw != nullptr) pw->pw_shell = shell;
    return pw;
}
}  // namespace

extern "C" struct passwd* getpwnam(const char* name) {
    static const auto real = reinterpret_cast<struct passwd* (*)(const char*)>(::dlsym(RTLD_NEXT, "getpwnam"));
    return with_shell(real(name));
}
extern "C" struct passwd* getpwuid(uid_t uid) {
    static const auto real = reinterpret_cast<struct passwd* (*)(uid_t)>(::dlsym(RTLD_NEXT, "getpwuid"));
    return with_shell(real(uid));
}
