// One serving loop owns this writer. During a call the writer alone accesses the store.
// The caller keeps advancing the links' previously staged states until the write returns.
#pragma once

#include "store/status.h"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <future>
#include <mutex>
#include <thread>
#include <utility>

namespace nexus::server {

class BatchWriter {
public:
    explicit BatchWriter(std::function<void()> pump) : pump_(std::move(pump)), thread_([this] { serve(); }) {}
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
