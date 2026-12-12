// One serving loop owns this writer. During a call the writer alone accesses the store.
// The caller keeps advancing the links' previously staged states until the write returns.
#pragma once

#include "store/status.h"

#include <pthread.h>
#include <signal.h>

#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <future>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace nexus::server {

class BatchWriter {
public:
    explicit BatchWriter(std::function<void()> pump) : pump_(std::move(pump)), thread_(start()) {}
    ~BatchWriter() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        ready_.notify_one();
        thread_.join();
    }

    // Only the serving thread calls run, never from pump. At most one outstanding write and
    // no queue. Wait for completion even if a link throws: work may borrow caller storage.
    template<class Write>
    store::Status run(Write write) {
        Task task(std::move(write));
        auto result = task.get_future();
        {
            std::lock_guard lock(mutex_);
            pending_ = std::move(task);
        }
        ready_.notify_one();
        try {
            // Service the links immediately, then at intervals during a long write.
            do {
                pump_();
            } while (result.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready);
        } catch (...) {
            result.wait();
            throw;
        }
        return result.get();
    }

private:
    using Task = std::packaged_task<store::Status()>;
    // Mask before creation so even the writer's first instruction is protected.
    // The loop keeps its original mask even when thread creation throws.
    std::thread start() {
        sigset_t stop, previous;
        sigemptyset(&stop);
        sigaddset(&stop, SIGTERM);
        sigaddset(&stop, SIGINT);
        const int error = ::pthread_sigmask(SIG_BLOCK, &stop, &previous);
        if (error != 0) throw std::system_error(error, std::generic_category(), "block writer stop signals");
        struct Restore {
            const sigset_t& mask;
            ~Restore() {
                // Continuing with stop signals masked would silently disable shutdown.
                if (::pthread_sigmask(SIG_SETMASK, &mask, nullptr) != 0) std::terminate();
            }
        } restore{previous};
        return std::thread([this] { serve(); });
    }

    void serve() {
        for (;;) {
            Task task;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [this] { return stopping_ || pending_.valid(); });
                if (stopping_) return;
                task = std::move(pending_);
            }
            task();
        }
    }

    std::function<void()> pump_;
    std::mutex mutex_;
    std::condition_variable ready_;
    Task pending_;
    bool stopping_ = false;
    std::thread thread_;
};

} // namespace nexus::server
