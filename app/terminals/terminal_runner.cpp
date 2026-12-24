#include "terminal_runner.h"

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <stdexcept>
#include <utility>
#include <vector>

namespace nexus::app::terminals {
namespace {

void open_pipe(int (&ends)[2]) {
    if (::pipe(ends) != 0) throw std::runtime_error("TerminalRunner: no pipe");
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

void close_pipe(int (&ends)[2]) {
    for (int& fd : ends) {
        if (fd >= 0) ::close(fd);
        fd = -1;
    }
}

}  // namespace

TerminalRunner::TerminalRunner(std::function<ShellLaunch()> launch, ScreenFactory screens)
    : launch_(std::move(launch)), screens_(std::move(screens)) {
    open_pipe(wake_);
    try {
        open_pipe(ready_);
        thread_ = std::thread([this] { run(); });
    } catch (...) {
        close_pipe(wake_);
        close_pipe(ready_);
        throw;
    }
}

TerminalRunner::~TerminalRunner() {
    {
        std::lock_guard<std::mutex> g(mu_);
        stopping_ = true;
    }
    ring(wake_[1]);
    thread_.join();
    for (TerminalEffect& e : orders_) wipe(e.input);
    close_pipe(wake_);
    close_pipe(ready_);
}

void TerminalRunner::post(TerminalEffect effect) {
    {
        std::lock_guard<std::mutex> g(mu_);
        orders_.push_back(std::move(effect));
    }
    ring(wake_[1]);
}

bool TerminalRunner::pull(TerminalReport& out) {
    std::lock_guard<std::mutex> g(mu_);
    if (!reported_) return false;
    drain(ready_[0]);
    reported_ = false;
    out = std::move(report_);
    report_ = TerminalReport{};
    return true;
}

void TerminalRunner::run() {
    TerminalShells shells(launch_(), screens_);
    std::vector<pollfd> fds;
    std::deque<TerminalEffect> orders;
    for (;;) {
        fds.clear();
        fds.push_back(pollfd{wake_[0], POLLIN, 0});
        shells.fds(fds);
        (void)::poll(fds.data(), static_cast<nfds_t>(fds.size()), shells.wait_ms());
        drain(wake_[0]);
        {
            std::lock_guard<std::mutex> g(mu_);
            if (stopping_) return;
            orders.swap(orders_);
        }
        for (TerminalEffect& e : orders) shells.apply(std::move(e));
        orders.clear();
        if (!shells.serve()) continue;
        TerminalReport next;
        shells.report(next);
        std::lock_guard<std::mutex> g(mu_);
        report_.views = std::move(next.views);
        for (auto& e : next.ended) report_.ended.push_back(std::move(e));
        if (!reported_) ring(ready_[1]);
        reported_ = true;
    }
}

}  // namespace nexus::app::terminals
