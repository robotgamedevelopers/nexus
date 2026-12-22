// What a core test program does when it is run as a child of itself: `<program> child <mode> [arguments]`. The
// functional tests and the reap walk start copies of themselves this way, so they need no other program.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "platform/platform.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "platform/handoff.h"
#include "platform/internal.h"
#else
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#endif

namespace children {

using namespace nexus::core::platform;

// Reads standard input until it closes.
inline void drain_input() {
    char buffer[256];
#if defined(_WIN32)
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD got = 0;
    while (in != nullptr && in != INVALID_HANDLE_VALUE && ReadFile(in, buffer, sizeof buffer, &got, nullptr) && got > 0) {
    }
#else
    while (::read(0, buffer, sizeof buffer) > 0) {
    }
#endif
}

inline void sleep_forever() {
#if defined(_WIN32)
    Sleep(INFINITE);
#else
    for (;;) ::pause();
#endif
}

inline void say(const std::string& line) {
    std::fputs((line + "\n").c_str(), stdout);
    std::fflush(stdout);
}

// Returns the child's exit code, or -1 when the program was not run as a child.
inline int run(int argc, char** argv) {
    if (argc < 3 || std::strcmp(argv[1], "child") != 0) return -1;
    const std::string mode = argv[2];
    const std::string arg = argc > 3 ? argv[3] : "";
    if (mode == "exit") return std::atoi(arg.c_str());
    if (mode == "wait-exit") {
        drain_input();
        return std::atoi(arg.c_str());
    }
    if (mode == "sleep") sleep_forever();
    if (mode == "ready-sleep") {
        // Says "ready" on its standard output from its own code, then never ends. A parent that has read the line knows
        // the child is past execve: Process::spawn returns when execve closes the report descriptor, which on Linux is
        // before the new image's argument and environment block is set up, so until then /proc/<pid>/environ reads as
        // zero bytes.
        say("ready");
        sleep_forever();
    }
    if (mode == "leave") {
        // Leaves the group it was spawned to lead for its parent's (as a job-control shell moves a process), then
        // never ends. (setsid is refused to a group leader.) Windows: a job cannot be left (core's job gives no
        // breakaway right), so it only says so and sleeps.
#if !defined(_WIN32)
        if (::setpgid(0, ::getpgid(::getppid())) != 0 || ::getpgid(0) == ::getpid()) return 11;
#endif
        say("left");
        sleep_forever();
    }
    if (mode == "env") {
        const char* value = std::getenv(arg.c_str());
        say(value != nullptr ? value : "<unset>");
        return 0;
    }
    if (mode == "cwd") {
        say(std::filesystem::current_path().string());
        return 0;
    }
    if (mode == "lock") {
        Lock lock;
        Status s = Lock::try_acquire(arg, lock);
        return s.ok() ? 0 : s.code == Code::busy ? 3 : 4;
    }
    if (mode == "group") {
        // A grandchild in the child's own group (POSIX), or in a job inside the child's (Windows), that would live
        // forever: only a kill of the group ends it.
#if defined(_WIN32)
        std::string self;
        if (!self_path(self).ok()) return 5;
        static Process grandchild;  // never destroyed: the child is killed, not ended
        SpawnOptions options;
        options.argv = {self, "child", "sleep"};
        if (!Process::spawn(options, grandchild).ok()) return 5;
        say(std::to_string(grandchild.pid()));
#else
        pid_t pid = ::fork();
        if (pid == 0) {
            ::close(0);
            ::close(1);
            ::close(2);
            sleep_forever();
        }
        say(std::to_string(pid));
#endif
        drain_input();
        return 0;
    }
#if !defined(_WIN32)
    if (mode == "fds") {
        // Every open descriptor below 1024.
        std::string open;
        for (int fd = 0; fd < 1024; ++fd) {
            if (::fcntl(fd, F_GETFD) >= 0) open += (open.empty() ? "" : " ") + std::to_string(fd);
        }
        ::dprintf(1, "%s\n", open.c_str());
        return 0;
    }
    if (mode == "read-fd") {
        char buffer[256];
        ssize_t n = ::pread(std::atoi(arg.c_str()), buffer, sizeof buffer, 0);
        if (n < 0) return 6;
        say(std::string(buffer, static_cast<std::size_t>(n)));
        return 0;
    }
#endif
    if (mode == "send-back") {
        // Connects to the listener named, receives a handle, and writes into it.
        Handle connection, received;
        if (!connect_local(arg, connection).ok()) return 7;
        if (!recv_handle(connection, received).ok()) return 8;
        if (!write_all(received, "hello", 5).ok()) return 9;
        return 0;
    }
#if defined(_WIN32)
    if (mode == "forge-handle") {
        // core.md H13 cross-process test: send a forged frame naming an unstaged open handle `c` (with a nonce no
        // handoff has), wait for the parent's go-byte after recv_handle refuses, then prove `c` is still open.
        Handle connection, c, d;
        if (!connect_local(arg, connection).ok()) return 7;
        if (!local_pair(c, d).ok()) return 8;
        handoff::Frame frame;
        frame.handle = static_cast<std::uint64_t>(static_cast<std::uintptr_t>(c.get()));
        if (!random_bytes(frame.nonce.data(), frame.nonce.size()).ok()) return 13;
        unsigned char forged[handoff::frame_bytes];
        handoff::encode(frame, forged);
        if (!write_all(connection, forged, sizeof forged).ok()) return 9;
        char go = 0;
        std::size_t got = 0;
        if (!read_some(connection, &go, 1, got).ok() || got != 1 || go != 'G') return 10;
        if (!write_all(c, "ok", 2).ok()) return 11;
        char buf[2] = {};
        if (!read_some(d, buf, sizeof buf, got).ok() || got != 2 || buf[0] != 'o' || buf[1] != 'k') return 12;
        return 0;
    }
    if (mode == "relay-handle") {
        // Stages one end of a pair for the parent with send_handle, then writes back each frame the parent sends it
        // (so the parent's recv_handle reads, from this process, frames the parent chose: tampered, true, replayed)
        // until a frame starting 'Q'; then reads what the parent wrote into the handle it took. Every wait bounded.
        Handle connection, c, d;
        if (!connect_local(arg, connection).ok()) return 7;
        if (!local_pair(c, d).ok()) return 8;
        if (!send_handle(connection, c.get()).ok()) return 9;
        for (;;) {
            unsigned char frame[handoff::frame_bytes];
            for (std::size_t have = 0, got = 0; have < sizeof frame; have += got) {
                if (!read_some_timeout(connection, frame + have, sizeof frame - have, 10000, got).ok() || got == 0) return 10;
            }
            if (frame[0] == 'Q') break;
            if (!write_all(connection, frame, sizeof frame).ok()) return 11;
        }
        char buf[2] = {};
        std::size_t got = 0;
        if (!read_some_timeout(d, buf, sizeof buf, 10000, got).ok() || got != 2 || buf[0] != 'o' || buf[1] != 'k') return 12;
        return 0;
    }
    if (mode == "expire-handle") {
        // Stages one end of a pair for the parent with a 50 ms deadline, waits (at most 10 s) until this process has
        // withdrawn and closed it, says "expired", then waits for the parent's go-byte and proves its own end still
        // works: the withdrawal closed only its own staged duplicate.
        internal::set_staged_deadline_for_test(50);
        Handle connection, c, d;
        if (!connect_local(arg, connection).ok()) return 7;
        if (!local_pair(c, d).ok()) return 8;
        if (!send_handle(connection, c.get()).ok()) return 9;
        for (int i = 0; i < 10000 && internal::staged_count_for_test() != 0; ++i) Sleep(1);
        if (internal::staged_count_for_test() != 0) return 10;
        say("expired");
        char go = 0;
        std::size_t got = 0;
        if (!read_some_timeout(connection, &go, 1, 10000, got).ok() || got != 1 || go != 'G') return 11;
        if (!write_all(c, "ok", 2).ok()) return 12;
        char buf[2] = {};
        if (!read_some_timeout(d, buf, sizeof buf, 10000, got).ok() || got != 2 || buf[0] != 'o' || buf[1] != 'k') return 13;
        return 0;
    }
#endif
    std::fprintf(stderr, "no child mode %s\n", mode.c_str());
    return 100;
}

}  // namespace children
