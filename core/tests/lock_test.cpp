// Unit tests of the single-owner lock (core/platform): held, busy with the holder named, released, taken again after
// its holder dies (no stale lock), moved, and every refusal. Locks taken in one process on one path conflict as two
// processes' would (flock and LockFileEx lock per open file). Across processes: process_test.
#include <filesystem>

#include "check.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <vector>
#endif

using namespace nexus::core::platform;
namespace fs = std::filesystem;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

std::string my_pid() {
#if defined(_WIN32)
    return std::to_string(GetCurrentProcessId());
#else
    return std::to_string(::getpid());
#endif
}

void holds_and_refuses() {
    Lock a, b;
    CHECK_OK(Lock::try_acquire("work/lock", a));
    CHECK(a.held());
    std::string holder;
    CHECK_OK(read_file("work/lock", 64, holder));
    CHECK(holder == my_pid() + "\n");
    Status busy = Lock::try_acquire("work/lock", b);
    CHECK_REFUSED(busy, Code::busy);
    CHECK(busy.what.find("by process " + my_pid()) != std::string::npos);
    CHECK(!b.held());
    a.release();
    CHECK(!a.held());
    CHECK(fs::exists("work/lock"));  // never deleted
    CHECK_OK(Lock::try_acquire("work/lock", b));
    CHECK(b.held());
    b.release();
    a.release();  // twice is nothing
}

// The holder dies: the OS closes its descriptor, and the lock is free at once.
void no_stale_lock() {
    Lock a, b;
    CHECK_OK(Lock::try_acquire("work/lock", a));
    a.abandon_for_test();
    CHECK(!a.held());
    CHECK_OK(Lock::try_acquire("work/lock", b));
    // A stale holder id left in the file names nobody: still taken.
    Lock c;
    CHECK_REFUSED(Lock::try_acquire("work/lock", c), Code::busy);
}

void moves() {
    Lock a;
    CHECK_OK(Lock::try_acquire("work/moved", a));
    Lock b = std::move(a);
    CHECK(b.held() && !a.held());
    Lock c;
    CHECK_REFUSED(Lock::try_acquire("work/moved", c), Code::busy);
    Lock d;
    CHECK_OK(Lock::try_acquire("work/other", d));
    d = std::move(b);  // releases what d held, takes b's
    CHECK(d.held());
    Lock e;
    CHECK_OK(Lock::try_acquire("work/other", e));
    CHECK_REFUSED(Lock::try_acquire("work/moved", c), Code::busy);
}

void refusals() {
    Lock a;
    CHECK_REFUSED(Lock::try_acquire("", a), Code::invalid);
    CHECK_REFUSED(Lock::try_acquire("work/", a), Code::invalid);
    CHECK_REFUSED(Lock::try_acquire(std::string("work/a\0b", 8), a), Code::invalid);
    CHECK_REFUSED(Lock::try_acquire("work/no/such/directory/lock", a), Code::not_found);
    fs::create_directories("work/a-directory");
    CHECK_REFUSED(Lock::try_acquire("work/a-directory", a), Code::invalid);
    // The OS's own refusal: a lock file the process may not write.
#if defined(_WIN32)
    CHECK_OK(durable_replace("work/read-only", "", 0));
    CHECK(SetFileAttributesW(L"work\\read-only", FILE_ATTRIBUTE_READONLY) != 0);
    CHECK_REFUSED(Lock::try_acquire("work/read-only", a), Code::os);
    SetFileAttributesW(L"work\\read-only", FILE_ATTRIBUTE_NORMAL);
#else
    CHECK(::geteuid() != 0);  // root may write anywhere: this test must not run as root
    fs::create_directories("work/read-only");
    fs::permissions("work/read-only", fs::perms::owner_read | fs::perms::owner_exec);
    CHECK_REFUSED(Lock::try_acquire("work/read-only/lock", a), Code::os);
    fs::permissions("work/read-only", fs::perms::owner_all);
#endif
    CHECK(!a.held());
}

void lock_fd_cloexec() {
#if !defined(_WIN32)
    std::vector<bool> was_open(1024, false);
    for (int fd = 0; fd < 1024; ++fd) was_open[static_cast<std::size_t>(fd)] = (::fcntl(fd, F_GETFD) >= 0);
    Lock lk;
    CHECK_OK(Lock::try_acquire("work/cloexec.lock", lk));
    int found = -1;
    for (int fd = 0; fd < 1024; ++fd) {
        if (!was_open[static_cast<std::size_t>(fd)] && ::fcntl(fd, F_GETFD) >= 0) {
            found = fd;
            break;
        }
    }
    CHECK(found >= 0);
    CHECK((::fcntl(found, F_GETFD) & FD_CLOEXEC) != 0);
#endif
}

}  // namespace

int main() {
    fs::remove_all("work");
    fs::create_directories("work");
    phase("holds_and_refuses");
    holds_and_refuses();
    phase("no_stale_lock");
    no_stale_lock();
    phase("moves");
    moves();
    phase("refusals");
    refusals();
    phase("lock_fd_cloexec");
    lock_fd_cloexec();
#if !defined(_WIN32)
    {
        const std::string p = "work/malformed_holder.lock";
        int fd = ::open(p.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        CHECK(fd >= 0);
        CHECK(::flock(fd, LOCK_EX | LOCK_NB) == 0);
        const char bad1[] = "99999999999999999999999\n";
        CHECK(::write(fd, bad1, sizeof(bad1) - 1) == static_cast<ssize_t>(sizeof(bad1) - 1));
        bool held = false;
        std::int64_t pid = -1;
        CHECK_OK(read_lock_holder_pid(p, held, pid));
        CHECK(held && pid == 0);
        CHECK(::ftruncate(fd, 0) == 0);
        CHECK(::lseek(fd, 0, SEEK_SET) == 0);
        const char bad2[] = "123abc\n";
        CHECK(::write(fd, bad2, sizeof(bad2) - 1) == static_cast<ssize_t>(sizeof(bad2) - 1));
        CHECK_OK(read_lock_holder_pid(p, held, pid));
        CHECK(held && pid == 0);
        ::close(fd);
    }
#endif
    fs::remove_all("work");
    return check::finish("core_lock_test");
}
