#include "terminal_runner.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace nexus::app::terminals {
namespace {

void open_pipe(int (&ends)[2]) {
    if (::pipe(ends) != 0) throw std::runtime_error("no pipe");
    for (const int fd : ends) {
        (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
        (void)::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    }
}

// A full pipe is as good as a written one: the other end is readable.
void ring(int fd) {
    const char byte = 1;
    while (::write(fd, &byte, 1) < 0 && errno == EINTR) {}
}

void drain(int fd) {
    char bytes[64];
    for (;;) {
        const ssize_t n = ::read(fd, bytes, sizeof bytes);
        if (n > 0 || (n < 0 && errno == EINTR)) continue;
        return;
    }
}

// Keeps the module this code is in loaded for the process's life: a thread left behind (~TerminalRunner) may wake after
// the application module was closed, and must find its code.
void keep_this_module() {
    // Null for a program that holds this code itself, a test: that is never unloaded.
    static void* const kept = [] {
        Dl_info self{};
        return ::dladdr(reinterpret_cast<const void*>(&keep_this_module), &self) != 0 && self.dli_fname != nullptr
                   ? ::dlopen(self.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE) : nullptr;
    }();
    (void)kept;
}

void close_pipe(int (&ends)[2]) {
    for (int& fd : ends) {
        if (fd >= 0) ::close(fd);
        fd = -1;
    }
}

}  // namespace

struct TerminalRunner::Shared {
    std::function<ShellLaunch()> launch;
    ScreenFactory screens;
    int wake[2] = {-1, -1};         // the loop writes: orders wait
    int ready[2] = {-1, -1};        // the thread writes: a report waits
    std::mutex mu;
    std::condition_variable gone;
    std::deque<TerminalEffect> orders;
    TerminalReport report;
    bool reported = false;
    bool stopping = false;
    bool ended = false;
    bool left_behind = false;       // ~TerminalRunner gave up waiting

    ~Shared() {
        for (TerminalEffect& e : orders) wipe(e.input);
        close_pipe(wake);
        close_pipe(ready);
    }
};

TerminalRunner::TerminalRunner(std::function<ShellLaunch()> launch, ScreenFactory screens)
    : s_(std::make_shared<Shared>()) {
    s_->launch = std::move(launch);
    s_->screens = std::move(screens);
    open_pipe(s_->wake);
    open_pipe(s_->ready);
    keep_this_module();
    std::thread([s = s_] {
        run(s);
        const std::lock_guard<std::mutex> g(s->mu);
        s->ended = true;
        s->gone.notify_all();
    }).detach();
}

TerminalRunner::~TerminalRunner() {
    std::unique_lock<std::mutex> lock(s_->mu);
    s_->stopping = true;
    ring(s_->wake[1]);
    if (!s_->gone.wait_for(lock, kStopWait, [this] { return s_->ended; })) {
        s_->left_behind = true;
        std::fprintf(stderr, "nexus engine: the terminals' thread is held by the system; it is left behind\n");
    }
}

int TerminalRunner::ready_fd() const { return s_->ready[0]; }

void TerminalRunner::post(TerminalEffect effect) {
    {
        const std::lock_guard<std::mutex> g(s_->mu);
        s_->orders.push_back(std::move(effect));
    }
    ring(s_->wake[1]);
}

bool TerminalRunner::pull(TerminalReport& out) {
    const std::lock_guard<std::mutex> g(s_->mu);
    if (!s_->reported) return false;
    drain(s_->ready[0]);
    s_->reported = false;
    out = std::move(s_->report);
    s_->report = TerminalReport{};
    ring(s_->wake[1]);
    return true;
}

void TerminalRunner::run(const std::shared_ptr<Shared>& s) {
    auto owned = std::make_unique<TerminalShells>(s->launch(), s->screens);
    TerminalShells& shells = *owned;
    std::vector<pollfd> fds;
    std::deque<TerminalEffect> orders;
    for (;;) {
        fds.clear();
        fds.push_back(pollfd{s->wake[0], POLLIN, 0});
        shells.fds(fds);
        (void)::poll(fds.data(), static_cast<nfds_t>(fds.size()), shells.wait_ms());
        drain(s->wake[0]);
        {
            const std::lock_guard<std::mutex> g(s->mu);
            if (s->stopping) {
                // Left behind, the process is ending: what the shells would be reaped with may be gone. Their terminals
                // close with the process, which hangs them up.
                if (s->left_behind) (void)owned.release();
                break;
            }
            orders.swap(s->orders);
        }
        for (TerminalEffect& e : orders) shells.apply(std::move(e));
        orders.clear();
        if (!shells.serve()) continue;
        {
            // The loop has not taken the last report: it is told of all of this in one, when it has (pull rings). But of
            // a shell's end at once: it must not reopen one that is gone.
            const std::lock_guard<std::mutex> g(s->mu);
            if (s->reported) {
                shells.take_ended(s->report.ended);
                continue;
            }
        }
        TerminalReport next;
        shells.report(next);
        const std::lock_guard<std::mutex> g(s->mu);
        s->report.views = std::move(next.views);
        for (auto& e : next.ended) s->report.ended.push_back(std::move(e));
        if (!s->reported) ring(s->ready[1]);
        s->reported = true;
    }
}

}  // namespace nexus::app::terminals
