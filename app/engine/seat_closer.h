// Closes the descriptors a seat had a hand in, off the engine loop.
//
// close() can wait: a TCP socket with SO_LINGER and unsent data waits as long as its opener chose, and dropping a Unix
// socket drops what is queued in it, so a lingering socket can sit inside a socket inside the one that was passed, at
// any depth. The loop takes those out and their linger off first (seat_endpoints.cpp take_queued), as far as its bounds go;
// past them, and for a file on a slow disk, a close still waits. The loop serves every AI, so it closes none of them: it hands them to
// the AI's own lane, whose one thread closes them in turn. A close that waits holds up that AI's other closes and
// nobody else's, and what may pile up behind it is bounded by who asks (SeatEndpointManager): no descriptors are read
// from an AI while one it passed is still being closed, and no connection is accepted past the count waiting here.
// Its life is app/engine/models/EngineSeatCloser.tla; app/tests/engine_seat_closer_walk.cpp walks this class against it.
#pragma once

#if !defined(_WIN32)

#include <dlfcn.h>

#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace nexus::app::engine {

class SeatCloser : public std::enable_shared_from_this<SeatCloser> {
public:
    enum class Kind { passed, own };

    // `close` closes one descriptor of the seat's, however long that takes. Never runs on this thread.
    void hand(Kind kind, std::function<void()> close) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            waiting_.push_back({kind, std::move(close)});
            ++(kind == Kind::passed ? passed_ : own_);
        }
        start();
    }

    // Starts the thread when there is work and none runs: one the system refused is tried again at the next pass.
    void start() {
        std::lock_guard<std::mutex> lock(mu_);
        if (running_ || waiting_.empty()) return;
        stay_loaded();
        try {
            std::thread([self = shared_from_this()] { self->run(); }).detach();
            running_ = true;
        } catch (const std::system_error&) {
        }
    }

    // Not closed yet, the one being closed among them.
    std::size_t passed() const {
        std::lock_guard<std::mutex> lock(mu_);
        return passed_;
    }
    std::size_t own() const {
        std::lock_guard<std::mutex> lock(mu_);
        return own_;
    }

private:
    // The engine is in a module the core unloads as its server ends, and a close may still be waiting then: the module
    // stays, so the thread returns into code that is there. In a program linked whole this finds nothing to do.
    static void stay_loaded() {
        static const bool kept = [] {
            static const char here = 0;
            Dl_info info{};
            return ::dladdr(&here, &info) != 0 && info.dli_fname != nullptr &&
                   ::dlopen(info.dli_fname, RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE) != nullptr;
        }();
        (void)kept;
    }

    struct Item {
        Kind kind;
        std::function<void()> close;
    };

    void run() {
        std::unique_lock<std::mutex> lock(mu_);
        while (!waiting_.empty()) {
            Item item = std::move(waiting_.front());
            waiting_.pop_front();
            lock.unlock();
            item.close();
            lock.lock();
            --(item.kind == Kind::passed ? passed_ : own_);
        }
        running_ = false;
    }

    mutable std::mutex mu_;
    std::deque<Item> waiting_;
    std::size_t passed_ = 0;
    std::size_t own_ = 0;
    bool running_ = false;
};

}  // namespace nexus::app::engine

#endif
