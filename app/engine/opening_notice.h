// While the server opens its store, which can take many seconds the first time, core is told so once a second from a thread
// of its own (AppHost::say_opening): core waits for the server's ready as long as it goes on hearing it, and shows it
// (core/supervisor/supervisor.h). The connection is this thread's alone while it lives: the open itself sends nothing. An
// open that has not ended after kLongest is taken to hang; core then gives it its usual time and judges it as any start.
#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace nexus::app::engine {

class OpeningNotice {
public:
    static constexpr std::chrono::milliseconds kEvery{1000};
    static constexpr std::chrono::minutes kLongest{10};

    // `say` answers false when it could not be said: nobody listens any more.
    explicit OpeningNotice(std::function<bool()> say, std::chrono::milliseconds every = kEvery)
        : say_(std::move(say)), every_(every), thread_([this] { run(); }) {}
    ~OpeningNotice() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            done_ = true;
        }
        cv_.notify_all();
        thread_.join();
    }
    OpeningNotice(const OpeningNotice&) = delete;
    OpeningNotice& operator=(const OpeningNotice&) = delete;

private:
    void run() {
        const auto until = std::chrono::steady_clock::now() + kLongest;
        std::unique_lock<std::mutex> lock(mu_);
        do {  // once at least, however soon the open is over
            lock.unlock();
            const bool said = say_();
            lock.lock();
            if (!said || cv_.wait_for(lock, every_, [this] { return done_; })) return;
        } while (std::chrono::steady_clock::now() < until);
    }

    std::function<bool()> say_;
    std::chrono::milliseconds every_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool done_ = false;
    std::thread thread_;    // last: it uses the others
};

}  // namespace nexus::app::engine
