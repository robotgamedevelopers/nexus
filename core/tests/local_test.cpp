// Functional tests of the local connections and handle passing (core/platform): a connected pair, a listener and
// its clients, a handle passed within a process and to a child, and every refusal; on POSIX, that nothing leaks a
// descriptor. Real sockets (Unix domain) and named pipes, so not a unit test; nothing touches the network.
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

#include "check.h"
#include "children.h"
#include "platform/internal.h"
#include "platform/local_timeout.h"

#if !defined(_WIN32)
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

using namespace nexus::core::platform;
namespace fs = std::filesystem;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

std::string self;

#if defined(_WIN32)
std::string endpoint(const std::string& name) { return "nexus-core-test-" + std::to_string(GetCurrentProcessId()) + "-" + name; }
#else
std::string endpoint(const std::string& name) { return "work/" + name + ".socket"; }
bool close_on_exec(const Handle& handle) {
    const int flags = ::fcntl(static_cast<int>(handle.get()), F_GETFD);
    return flags >= 0 && (flags & FD_CLOEXEC) != 0;
}

int open_descriptors() {
    int n = 0;
    for (int fd = 0; fd < 1024; ++fd) n += ::fcntl(fd, F_GETFD) >= 0 ? 1 : 0;
    return n;
}
#endif

std::string receive(const Handle& h, std::size_t want) {
    std::string out;
    char buffer[64];
    while (out.size() < want) {
        std::size_t got = 0;
        if (!read_some(h, buffer, std::min(sizeof buffer, want - out.size()), got).ok() || got == 0) break;
        out.append(buffer, got);
    }
    return out;
}

void pair() {
    Handle a, b;
    CHECK_OK(local_pair(a, b));
#if !defined(_WIN32)
    CHECK(close_on_exec(a));
    CHECK(close_on_exec(b));
#endif
    CHECK_OK(write_all(a, "ping", 4));
    CHECK(receive(b, 4) == "ping");
    CHECK_OK(write_all(b, "pong!", 5));
    CHECK(receive(a, 5) == "pong!");
    // As much as the OS buffers hold, written before it is read.
    std::string block(4096, 'x');
    CHECK_OK(write_all(a, block.data(), block.size()));
    CHECK(receive(b, block.size()) == block);
    a.reset();
    std::size_t got = 99;
    char c;
    CHECK_OK(read_some(b, &c, 1, got));
    CHECK(got == 0);
    CHECK_REFUSED(write_all(b, "x", 1), Code::closed);
}

void poll_listener() {
    const std::string name = endpoint("poll");
    Listener first;
    CHECK_OK(Listener::listen(name, first));
    bool got = true;
    Handle server;
    CHECK_OK(first.accept_ready(server, got));
    CHECK(!got && !server.valid());
    Listener live;
    live = std::move(first);
    for (int i = 0; i < 3; ++i) {
        CHECK_OK(live.accept_ready(server, got));
        CHECK(!got);
        Handle client;
        CHECK_OK(connect_local(name, client));
        if (i == 1) {
            CHECK_OK(live.accept(server));
        } else {
            for (int tries = 0; !got && tries < 1000; ++tries) {
                CHECK_OK(live.accept_ready(server, got));
                if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            CHECK(got);
        }
        if (!server.valid()) return;
        CHECK_OK(write_all(client, "x", 1));
        CHECK(receive(server, 1) == "x");
        server.reset();
    }
    CHECK_OK(live.accept_ready(server, got));
    CHECK(!got);
    live.close();
    CHECK_REFUSED(live.accept_ready(server, got), Code::closed);
    CHECK(!got);
    CHECK_OK(Listener::listen(name, first));
}

void listen_accept_connect() {
    const std::string name = endpoint("one");
    Listener listener;
    CHECK_OK(Listener::listen(name, listener));
#if !defined(_WIN32)
    // Owner-only on a made-up path: another user must not be able to connect.
    struct stat mode;
    CHECK(::lstat(name.c_str(), &mode) == 0);
    CHECK(S_ISSOCK(mode.st_mode));
    CHECK((mode.st_mode & 0777) == 0600);
#endif
    // Two clients one after the other, each accepted.
    for (int i = 0; i < 2; ++i) {
        Handle client, server;
        CHECK_OK(connect_local(name, client));
        CHECK_OK(listener.accept(server));
#if !defined(_WIN32)
        CHECK(close_on_exec(client));
        CHECK(close_on_exec(server));
#endif
        CHECK_OK(write_all(client, "hi", 2));
        CHECK(receive(server, 2) == "hi");
        CHECK_OK(write_all(server, "yo", 2));
        CHECK(receive(client, 2) == "yo");
    }
    Listener second;
    CHECK_REFUSED(Listener::listen(name, second), Code::busy);
    listener.close();
#if !defined(_WIN32)
    CHECK(!fs::exists(name));  // the socket goes with the listener
#endif
    Handle h;
    CHECK_REFUSED(listener.accept(h), Code::closed);
    CHECK_REFUSED(connect_local(name, h), Code::not_found);
    // The name is free again once closed.
    CHECK_OK(Listener::listen(name, second));

    // A client that connects and closes before the accept: still a connection, its first read the end, and the
    // listener goes on accepting (a Windows pipe instance once refused every accept after it). Two at once: a Windows
    // listener keeps two instances waiting, and a third client would wait for an accept to free one.
    for (int i = 0; i < 2; ++i) {
        Handle gone_client;
        CHECK_OK(connect_local(name, gone_client));
        gone_client.reset();
    }
    for (int i = 0; i < 2; ++i) {
        Handle server;
        CHECK_OK(second.accept(server));
        char c;
        std::size_t got = 99;
        CHECK_OK(read_some(server, &c, 1, got));
        CHECK(got == 0);
    }
    Handle client, server;
    CHECK_OK(connect_local(name, client));
    CHECK_OK(second.accept(server));
    CHECK_OK(write_all(client, "ok", 2));
    CHECK(receive(server, 2) == "ok");
}

// Full duplex on one handle: a thread blocked reading it does not hold up a write on it from another thread.
// (Not `near` and `far`: windows.h defines both as macros.)
void duplex(const Handle& here, const Handle& there) {
    std::string got;
    std::thread reader([&] { got = receive(here, 5); });
    CHECK_OK(write_all(here, "out", 3));   // while the reader is (very likely) blocked on `here`
    CHECK(receive(there, 3) == "out");
    CHECK_OK(write_all(there, "back!", 5));  // unblocks the reader
    reader.join();
    CHECK(got == "back!");
}

void full_duplex() {
    Handle a, b;
    CHECK_OK(local_pair(a, b));
    duplex(a, b);
    const std::string name = endpoint("duplex");
    Listener listener;
    CHECK_OK(Listener::listen(name, listener));
    Handle client, server;
    CHECK_OK(connect_local(name, client));
    CHECK_OK(listener.accept(server));
    duplex(server, client);
    duplex(client, server);
}

void refusals() {
    Listener l;
    Handle h;
    CHECK_REFUSED(Listener::listen("", l), Code::invalid);
    CHECK_REFUSED(Listener::listen(std::string("a\0b", 3), l), Code::invalid);
    CHECK_REFUSED(connect_local("", h), Code::invalid);
    CHECK_REFUSED(connect_local(endpoint("nobody"), h), Code::not_found);
#if defined(_WIN32)
    CHECK_REFUSED(Listener::listen("back\\slash", l), Code::invalid);
    CHECK_REFUSED(Listener::listen(std::string(300, 'n'), l), Code::too_long);
    CHECK_REFUSED(connect_local(std::string(300, 'n'), h), Code::too_long);
#else
    const std::string long_path = "work/" + std::string(200, 'n');
    CHECK_REFUSED(Listener::listen(long_path, l), Code::too_long);
    CHECK_REFUSED(connect_local(long_path, h), Code::too_long);
    // Exact sun_path boundary: limit + 1 (104 on macOS, 108 on Linux) must be refused with both path length and limit.
    {
        constexpr std::size_t kSunLimit = sizeof(sockaddr_un::sun_path) - 1;
        const std::string over_limit = "work/" + std::string(kSunLimit + 1 - 5, 'x');
        CHECK(over_limit.size() == kSunLimit + 1);
        const std::string want_len = std::to_string(over_limit.size()) + " bytes";
        const std::string want_lim = std::to_string(kSunLimit) + " bytes";
        const Status ls = Listener::listen(over_limit, l);
        CHECK(ls.code == Code::too_long);
        CHECK(ls.what.find(want_len) != std::string::npos);
        CHECK(ls.what.find(want_lim) != std::string::npos);
        const Status cs = connect_local(over_limit, h);
        CHECK(cs.code == Code::too_long);
        CHECK(cs.what.find(want_len) != std::string::npos);
        CHECK(cs.what.find(want_lim) != std::string::npos);
    }
    CHECK_REFUSED(Listener::listen("work/no/such/directory/socket", l), Code::not_found);
    // A file that is not a socket is not ours to remove.
    std::ofstream("work/plain") << "a plain file";
    CHECK_REFUSED(Listener::listen("work/plain", l), Code::exists);
    CHECK(fs::exists("work/plain"));
    // A socket left by a listener that died is replaced.
    int dead = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    std::strcpy(addr.sun_path, "work/dead.socket");
    CHECK(::bind(dead, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0);
    ::close(dead);
    CHECK(fs::exists("work/dead.socket"));
    CHECK_OK(Listener::listen("work/dead.socket", l));
    struct stat dead_mode;
    CHECK(::lstat("work/dead.socket", &dead_mode) == 0 && S_ISSOCK(dead_mode.st_mode) &&
          (dead_mode.st_mode & 0777) == 0600);
    // A symlink is not a socket, and listen must not chmod what it points at. Made-up names.
    std::ofstream("work/mode-victim") << "made-up";
    CHECK(::chmod("work/mode-victim", 0644) == 0);
    CHECK(::symlink("mode-victim", "work/mode-link.socket") == 0);
    CHECK_REFUSED(Listener::listen("work/mode-link.socket", l), Code::exists);
    struct stat victim;
    CHECK(::lstat("work/mode-victim", &victim) == 0 && (victim.st_mode & 0777) == 0644);
    CHECK(fs::is_symlink("work/mode-link.socket"));
    Handle client, server;
    CHECK_OK(connect_local("work/dead.socket", client));
    CHECK_OK(l.accept(server));
    // The live listener holds `<name>.lock`: a second listen is busy, and never replaces the live one's socket.
    CHECK(fs::exists("work/dead.socket.lock"));
    Listener rival;
    CHECK_REFUSED(Listener::listen("work/dead.socket", rival), Code::busy);
    Handle client2, server2;
    CHECK_OK(connect_local("work/dead.socket", client2));
    CHECK_OK(l.accept(server2));
    // The OS's own refusal: a directory the process may not write in (not as root).
    CHECK(::geteuid() != 0);
    fs::create_directories("work/read-only");
    fs::permissions("work/read-only", fs::perms::owner_read | fs::perms::owner_exec);
    Listener m;
    CHECK_REFUSED(Listener::listen("work/read-only/socket", m), Code::os);
    fs::permissions("work/read-only", fs::perms::owner_all);
#endif
}

// A handle passed across one pair carries the other pair's end: what is written into the received handle arrives.
void pass_within() {
    Handle a, b, c, d;
    CHECK_OK(local_pair(a, b));
    CHECK_OK(local_pair(c, d));
    CHECK_OK(send_handle(a, c.get()));
    Handle received;
    CHECK_OK(recv_handle(b, received));
    CHECK(received.valid() && received.get() != c.get());
#if !defined(_WIN32)
    CHECK(close_on_exec(received));
#endif
    c.reset();  // the sender's own copy closed: the passed one still works
    CHECK_OK(write_all(received, "through", 7));
    CHECK(receive(d, 7) == "through");

    CHECK_REFUSED(send_handle(a, invalid_handle), Code::invalid);
    a.reset();
    CHECK_REFUSED(recv_handle(b, received), Code::closed);
}

#if !defined(_WIN32)
// A message carrying two descriptors, or none: refused, and every descriptor it carried closed.
void pass_refusals() {
    Handle a, b, c, d;
    CHECK_OK(local_pair(a, b));
    CHECK_OK(local_pair(c, d));
    int before = open_descriptors();
    char byte = 'H';
    iovec io = {&byte, 1};
    union {
        cmsghdr align;
        char bytes[CMSG_SPACE(sizeof(int) * 2)];
    } control = {};
    msghdr message = {};
    message.msg_iov = &io;
    message.msg_iovlen = 1;
    message.msg_control = control.bytes;
    message.msg_controllen = sizeof control.bytes;
    cmsghdr* header = CMSG_FIRSTHDR(&message);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof(int) * 2);
    int two[2] = {static_cast<int>(c.get()), static_cast<int>(d.get())};
    std::memcpy(CMSG_DATA(header), two, sizeof two);
    CHECK(::sendmsg(static_cast<int>(a.get()), &message, 0) == 1);
    Handle received;
    CHECK_REFUSED(recv_handle(b, received), Code::invalid);
    CHECK(!received.valid());
    CHECK(open_descriptors() == before);
    CHECK_OK(write_all(a, "H", 1));
    CHECK_REFUSED(recv_handle(b, received), Code::invalid);
    CHECK(open_descriptors() == before);
}
#else
void pass_refusals() {
    Handle a, b, received;
    CHECK_OK(local_pair(a, b));
    CHECK_OK(write_all(a, "Xnothing!", 9));
    CHECK_REFUSED(recv_handle(b, received), Code::invalid);
    CHECK(!received.valid());

    // core.md H13: across processes (taking the OpenEventW + DuplicateHandle path, not same-PID take_staged),
    // a forged 'H' frame carrying an unstaged open handle in the child must be refused with Code::invalid
    // without closing the child's handle.
    const std::string name = endpoint("forge");
    Listener listener;
    CHECK_OK(Listener::listen(name, listener));
    Process child;
    SpawnOptions options;
    options.argv = {self, "child", "forge-handle", name};
    CHECK_OK(Process::spawn(options, child));
    Handle connection;
    CHECK_OK(listener.accept(connection));
    CHECK_REFUSED(recv_handle(connection, received), Code::invalid);
    CHECK(!received.valid());
    CHECK_OK(write_all(connection, "G", 1));
    ExitStatus status;
    CHECK_OK(child.wait(status));
    CHECK(!status.signaled && status.code == 0);
}

// Reads one whole handoff frame, raw, from the connection (at most 10 s).
bool read_frame(const Handle& connection, unsigned char (&frame)[handoff::frame_bytes]) {
    for (std::size_t have = 0, got = 0; have < sizeof frame; have += got) {
        if (!read_some_timeout(connection, frame + have, sizeof frame - have, 10000, got).ok() || got == 0) return false;
    }
    return true;
}

// The handoff's nonce binds a frame to one handoff (handoff.h): a child stages a handle for this process, which reads
// the child's frame raw and has the child write frames back to it. A frame with another nonce, or naming another
// handle value with the true nonce, opens nothing and is refused; the true frame is taken once; the same frame again
// (a replay) is refused, because the claim was taken; and the handle taken is the child's pair end.
void pass_nonce_bound() {
    const std::string name = endpoint("relay");
    Listener listener;
    CHECK_OK(Listener::listen(name, listener));
    Process child;
    SpawnOptions options;
    options.argv = {self, "child", "relay-handle", name};
    CHECK_OK(Process::spawn(options, child));
    Handle connection, received;
    CHECK_OK(listener.accept(connection));
    unsigned char frame[handoff::frame_bytes] = {};
    CHECK(read_frame(connection, frame));
    unsigned char other_nonce[handoff::frame_bytes];
    std::memcpy(other_nonce, frame, sizeof frame);
    other_nonce[handoff::frame_bytes - 1] ^= 0x01;
    CHECK_OK(write_all(connection, other_nonce, sizeof other_nonce));
    CHECK_REFUSED(recv_handle_timeout(connection, received, 10000), Code::invalid);
    CHECK(!received.valid());
    unsigned char other_handle[handoff::frame_bytes];
    std::memcpy(other_handle, frame, sizeof frame);
    other_handle[1] ^= 0x04;  // the next handle value: handle values are multiples of four
    CHECK_OK(write_all(connection, other_handle, sizeof other_handle));
    CHECK_REFUSED(recv_handle_timeout(connection, received, 10000), Code::invalid);
    CHECK(!received.valid());
    CHECK_OK(write_all(connection, frame, sizeof frame));
    CHECK_OK(recv_handle_timeout(connection, received, 10000));
    CHECK(received.valid());
    Handle again;
    CHECK_OK(write_all(connection, frame, sizeof frame));
    CHECK_REFUSED(recv_handle_timeout(connection, again, 10000), Code::invalid);
    CHECK(!again.valid());
    CHECK_OK(write_all(received, "ok", 2));
    unsigned char quit[handoff::frame_bytes] = {'Q'};
    CHECK_OK(write_all(connection, quit, sizeof quit));
    ExitStatus status;
    CHECK_OK(child.wait(status));
    CHECK(!status.signaled && status.code == 0);
}

// The sender withdraws a handle nobody took by its deadline, closing only its own staged duplicate: a child stages a
// handle with a 50 ms deadline and says when it has withdrawn it; then the frame, read late, is refused, and the
// child's own end still works.
void pass_withdrawn() {
    const std::string name = endpoint("expire");
    Listener listener;
    CHECK_OK(Listener::listen(name, listener));
    Handle out_read, out_write;
    CHECK_OK(local_pair(out_read, out_write));
    Process child;
    SpawnOptions options;
    options.argv = {self, "child", "expire-handle", name};
    options.handles = {{1, out_write.get()}};
    CHECK_OK(Process::spawn(options, child));
    out_write.reset();
    Handle connection, received;
    CHECK_OK(listener.accept(connection));
    std::string said;
    for (int i = 0; i < 100 && said.find('\n') == std::string::npos; ++i) {
        char buffer[64];
        std::size_t got = 0;
        if (!read_some_timeout(out_read, buffer, sizeof buffer, 10000, got).ok() || got == 0) break;
        said.append(buffer, got);
    }
    CHECK(said.rfind("expired", 0) == 0);
    CHECK_REFUSED(recv_handle_timeout(connection, received, 10000), Code::invalid);
    CHECK(!received.valid());
    CHECK_OK(write_all(connection, "G", 1));
    ExitStatus status;
    CHECK_OK(child.wait(status));
    CHECK(!status.signaled && status.code == 0);
}
#endif

void timed_io() {
    struct Watchdog {
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        std::thread worker;
        explicit Watchdog(int limit_ms) : worker([this, limit_ms] {
            std::unique_lock<std::mutex> lk(mu);
            if (!cv.wait_for(lk, std::chrono::milliseconds(limit_ms), [this] { return done; })) {
                std::fprintf(stderr, "WATCHDOG: timed_io blocked past %d ms\n", limit_ms);
                std::fflush(stderr);
                std::_Exit(2);
            }
        }) {}
        ~Watchdog() {
            {
                std::lock_guard<std::mutex> lk(mu);
                done = true;
            }
            cv.notify_all();
            if (worker.joinable()) worker.join();
        }
    } guard(8000);

    Handle inv;
    CHECK(!write_all_timeout(inv, "x", 1, 10).ok());
    std::size_t got = 0;
    char byte = 0;
    CHECK_REFUSED(read_some_timeout(inv, &byte, 1, 10, got), Code::closed);

    {
        Handle a, b;
        CHECK_OK(local_pair(a, b));
        CHECK_REFUSED(write_all_timeout(a, nullptr, 4, 10), Code::invalid);
        CHECK_REFUSED(read_some_timeout(a, nullptr, 4, 10, got), Code::invalid);
        CHECK_REFUSED(read_some_timeout(a, &byte, 0, 10, got), Code::invalid);
        CHECK_REFUSED(read_some_timeout(a, &byte, 1, 0, got), Code::busy);
        CHECK_REFUSED(read_some_timeout(b, &byte, 1, 0, got), Code::busy);

        CHECK_OK(write_all_timeout(a, "fast", 4, 0));
        CHECK_OK(read_some_timeout(b, &byte, 1, 50, got));
        CHECK(got == 1 && byte == 'f');
        CHECK(receive(b, 3) == "ast");

        CHECK_OK(write_all_timeout(b, "sync", 4, 40));
        CHECK_OK(read_some_timeout(a, &byte, 1, 50, got));
        CHECK(got == 1 && byte == 's');
        CHECK(receive(a, 3) == "ync");
    }

    // Exercise buffer saturation + deadline enforcement on BOTH ends (overlapped `a` and synchronous `b` on Windows).
    for (int which = 0; which < 2; ++which) {
        Handle a, b;
        CHECK_OK(local_pair(a, b));
        Handle& writer = (which == 0) ? a : b;
        const std::string chunk(16384, static_cast<char>('A' + which));
        bool hit_busy = false;
        const auto fill_start = std::chrono::steady_clock::now();
        for (int i = 0; i < 2048; ++i) {
            Status ws = write_all_timeout(writer, chunk.data(), chunk.size(), 0);
            if (ws.code == Code::busy) {
                hit_busy = true;
                break;
            }
            CHECK_OK(ws);
        }
        CHECK(hit_busy);
        const auto fill_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - fill_start).count();
        CHECK(fill_ms < 2500);

        const auto t0 = std::chrono::steady_clock::now();
        CHECK_REFUSED(write_all_timeout(writer, chunk.data(), chunk.size(), 25), Code::busy);
        const auto wait_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        CHECK(wait_ms < 1500);
    }

    // Synchronous end `b` unblocks cleanly when reader drains `a`, and reports `closed` when `a` closes while full.
    {
        Handle a, b;
        CHECK_OK(local_pair(a, b));
        const std::size_t total = 256u * 1024u;
        std::string payload(total, '\0');
        for (std::size_t i = 0; i < total; ++i) payload[i] = static_cast<char>('a' + (i % 26));
        std::string drained;
        std::thread reader([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            char rbuf[16384];
            while (drained.size() < total) {
                std::size_t n = 0;
                if (!read_some(a, rbuf, std::min(sizeof rbuf, total - drained.size()), n).ok() || n == 0) break;
                drained.append(rbuf, n);
            }
        });
        CHECK_OK(write_all_timeout(b, payload.data(), payload.size(), 3000));
        reader.join();
        CHECK(drained == payload);
    }
    {
        Handle a, b;
        CHECK_OK(local_pair(a, b));
        const std::string chunk(16384, 'z');
        for (int i = 0; i < 2048; ++i) {
            if (write_all_timeout(b, chunk.data(), chunk.size(), 0).code == Code::busy) break;
        }
        a.reset();
        CHECK_REFUSED(write_all_timeout(b, "x", 1, 50), Code::closed);
    }

#if defined(_WIN32)
    // Unsupported synchronous non-pipe handles must be rejected explicitly BEFORE writing any bytes.
    {
        Handle spare;
        CHECK_OK(internal::open_spare_handle(spare));
        CHECK_REFUSED(write_all_timeout(spare, "abc", 3, 0), Code::invalid);
        CHECK_REFUSED(write_all_timeout(spare, "abc", 3, 25), Code::invalid);

        HANDLE raw = CreateFileW(L"work\\sync_reject.bin", GENERIC_READ | GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(raw != INVALID_HANDLE_VALUE);
        Handle sync_file(reinterpret_cast<native_handle>(raw));
        CHECK_REFUSED(write_all_timeout(sync_file, "never-written", 13, 0), Code::invalid);
        CHECK_REFUSED(write_all_timeout(sync_file, "never-written", 13, 25), Code::invalid);
        CHECK_REFUSED(write_all_timeout(sync_file, "", 0, 10), Code::invalid);
        sync_file.reset();
        std::uint64_t fsz = 99;
        CHECK_OK(file_size("work/sync_reject.bin", fsz));
        CHECK(fsz == 0);
    }
#endif
}

// The daemon creates both ends, then passes the client end to the app as stdin.
// Keep the sender alive until the parent has actually received and used its handle.
int send_from_child() {
    Handle connection(standard_handle(0)), mine, theirs;
    if (!local_pair(mine, theirs).ok()) return 1;
    if (!send_handle(connection, theirs.get()).ok()) return 2;
    theirs.reset();
    char byte = 0;
    std::size_t got = 0;
    return read_some_timeout(mine, &byte, 1, 5000, got).ok() && got == 1 && byte == 'Y' ? 0 : 3;
}

void pass_from_child() {
    Handle connection, inherited;
    CHECK_OK(local_pair(connection, inherited));
    Process child;
    SpawnOptions options;
    options.argv = {self, "send-from-inherited"};
    options.handles = {{0, inherited.get()}};
    CHECK_OK(Process::spawn(options, child));
    inherited.reset();
    if (!child.running()) return;
#if defined(_WIN32)
    CHECK_OK(child.bind_inherited_peer(connection));
#endif
    Handle moved(std::move(connection)), received;
    CHECK_OK(recv_handle_timeout(moved, received, 5000));
    CHECK_OK(write_all(received, "Y", 1));
    ExitStatus status;
    CHECK_OK(child.wait(status));
    CHECK(!status.signaled && status.code == 0);
}

// To another process: the child connects, receives one end of a pair, and writes into it.
void pass_to_child() {
    const std::string name = endpoint("child");
    Listener listener;
    CHECK_OK(Listener::listen(name, listener));
    Process child;
    SpawnOptions options;
    options.argv = {self, "child", "send-back", name};
    CHECK_OK(Process::spawn(options, child));
    Handle connection, mine, theirs;
    CHECK_OK(listener.accept(connection));
    CHECK_OK(local_pair(mine, theirs));
    CHECK_OK(send_handle(connection, theirs.get()));
    theirs.reset();
    CHECK(receive(mine, 5) == "hello");
    ExitStatus status;
    CHECK_OK(child.wait(status));
    CHECK(!status.signaled && status.code == 0);
    // The child has exited, so its copy is closed, and this process's own is too: the end of `mine` is closed once
    // the sender has closed its staged duplicate as well (Windows: on the child's ACK, not left for later). At most
    // 10 s.
    char byte = 0;
    std::size_t got = 1;
    CHECK_OK(read_some_timeout(mine, &byte, 1, 10000, got));
    CHECK(got == 0);
}

void connect_timeout() {
    Handle missing;
    CHECK_REFUSED(connect_local_timeout(endpoint("nobody_timeout"), 50, missing), Code::not_found);
    CHECK_REFUSED(connect_local_timeout("", 50, missing), Code::invalid);

    const std::string name = endpoint("conn_timeout");
    Listener listener;
    CHECK_OK(Listener::listen(name, listener));
    {
        Handle client, server;
        CHECK_OK(connect_local_timeout(name, 1000, client));
        CHECK_OK(listener.accept(server));
        CHECK_OK(write_all_timeout(client, "ping", 4, 1000));
        CHECK(receive(server, 4) == "ping");
    }
#if defined(_WIN32)
    // A freshly opened Windows Listener starts with two pipe instances waiting (handle_ + spare_); connecting two
    // clients before any accept() exhausts both instances so a third client hits ERROR_PIPE_BUSY.
    {
        const std::string busy_name = endpoint("conn_busy");
        Listener busy_listener;
        CHECK_OK(Listener::listen(busy_name, busy_listener));
        Handle c1, c2, c3;
        CHECK_OK(connect_local_timeout(busy_name, 1000, c1));
        CHECK_OK(connect_local_timeout(busy_name, 1000, c2));
        CHECK_REFUSED(connect_local_timeout(busy_name, 0, c3), Code::busy);
        const auto t0 = std::chrono::steady_clock::now();
        CHECK_REFUSED(connect_local_timeout(busy_name, 80, c3), Code::busy);
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        CHECK(elapsed_ms >= 40 && elapsed_ms < 3000);

        Handle s1, s2, s3;
        bool got1 = false, got2 = false, got3 = false;
        CHECK_OK(busy_listener.accept_ready(s1, got1));
        CHECK(got1);
        CHECK_OK(connect_local_timeout(busy_name, 1000, c3));
        CHECK_OK(busy_listener.accept_ready(s2, got2));
        CHECK(got2);
        if (c3.valid()) {
            CHECK_OK(busy_listener.accept_ready(s3, got3));
            CHECK(got3);
        }
    }
#endif
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "send-from-inherited") return send_from_child();
    int child = children::run(argc, argv);
    if (child >= 0) return child;
    CHECK_OK(self_path(self));
    fs::remove_all("work");
    fs::create_directories("work");
#if !defined(_WIN32)
    int before = open_descriptors();
#endif
    phase("pair");
    pair();
    phase("poll_listener");
    poll_listener();
    phase("listen_accept_connect");
    listen_accept_connect();
    phase("full_duplex");
    full_duplex();
    phase("refusals");
    refusals();
    phase("pass_within");
    pass_within();
    phase("pass_refusals");
    pass_refusals();
#if defined(_WIN32)
    phase("pass_nonce_bound");
    pass_nonce_bound();
    phase("pass_withdrawn");
    pass_withdrawn();
#endif
    phase("timed_io");
    timed_io();
    phase("connect_timeout");
    connect_timeout();
    phase("pass_from_child");
    pass_from_child();
    phase("pass_to_child");
    pass_to_child();
#if !defined(_WIN32)
    CHECK(open_descriptors() == before);
#endif
    fs::remove_all("work");
    return check::finish("core_local_test");
}
