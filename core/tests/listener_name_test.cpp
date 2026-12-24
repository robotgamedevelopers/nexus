// A listener's socket and a name that another process changes between its bind and its listen. The calls that change a
// mode by path, and listen itself, are wrapped in this executable alone (--wrap, Linux): the first of them moves the
// socket aside and puts a link to a file in its place, as such a process could in a directory it may write.
#include "check.h"
#include "platform/platform.h"

#include <cstdio>
#include <fstream>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
const char* const kName = "swap/one.socket";
int swaps = 0;
void swap_name() {
    if (swaps++ != 0) return;
    CHECK(std::rename(kName, "swap/aside") == 0);
    CHECK(::symlink("victim", kName) == 0);
}
unsigned mode_of(const char* path) {
    struct stat st {};
    CHECK(::lstat(path, &st) == 0);
    return static_cast<unsigned>(st.st_mode & 0777);
}
}  // namespace

extern "C" {
int __real_chmod(const char*, mode_t);
int __real_fchmodat(int, const char*, mode_t, int);
int __real_listen(int, int);
int __wrap_chmod(const char* path, mode_t mode) { swap_name(); return __real_chmod(path, mode); }
int __wrap_fchmodat(int dir, const char* path, mode_t mode, int flags) {
    swap_name();
    return __real_fchmodat(dir, path, mode, flags);
}
int __wrap_listen(int fd, int backlog) { swap_name(); return __real_listen(fd, backlog); }
}

int main() {
    ::umask(0);
    (void)::mkdir("swap", 0700);
    // The lock file made under the narrow umask below cannot be opened again: it goes too.
    for (const char* old : {kName, "swap/aside", "swap/victim", "swap/narrow.socket", "swap/narrow.socket.lock"}) (void)::unlink(old);
    std::ofstream("swap/victim") << "made up";
    CHECK(__real_chmod("swap/victim", 0644) == 0);
    {
        nexus::core::platform::Listener listener;
        (void)nexus::core::platform::Listener::listen(kName, listener);  // it may refuse, or listen on what it bound
        CHECK(swaps > 0);
        CHECK(mode_of("swap/victim") == 0644);  // the file the link names is not changed
        CHECK(mode_of("swap/aside") == 0600);   // and nobody else may connect to the socket, wherever its name went
    }
    // A umask that takes from the owner: refused, saying so, and nothing is left behind.
    ::umask(0277);
    nexus::core::platform::Listener narrow;
    const auto refused = nexus::core::platform::Listener::listen("swap/narrow.socket", narrow);
    ::umask(0077);
    CHECK(refused.code == nexus::core::platform::Code::os && refused.what.find("0600") != std::string::npos);
    struct stat gone {};
    CHECK(::lstat("swap/narrow.socket", &gone) != 0);
    return check::finish("listener_name");
}
