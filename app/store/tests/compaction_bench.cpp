// Times store compaction on a large store, for the record (not a test; nothing here is judged).
//
//   app_store_compaction_bench DIR RECORDS VALUE_BYTES
//
// DIR is emptied first. Prints, in milliseconds: one in-line compact() (what a commit past auto_compact_bytes cost
// the engine's loop before), then the off-thread path's begin and finish (what the loop pays now), the build on a
// worker thread, and the latency of the commits the owner made while the build ran.
#include "store.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

using namespace nexus::app::store;
using Clock = std::chrono::steady_clock;

namespace {

double ms_since(Clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

bool commit_one(Store& s, const std::string& key, std::size_t value_bytes) {
    return s.transact([&](Transaction& tx) { return tx.put("w", key, Bytes(value_bytes, 0x5a)); }).is_ok();
}

double percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    return v[static_cast<std::size_t>(p * static_cast<double>(v.size() - 1))];
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s DIR RECORDS VALUE_BYTES\n", argv[0]);
        return 2;
    }
    const std::string dir = argv[1];
    const std::size_t records = std::strtoull(argv[2], nullptr, 10);
    const std::size_t value_bytes = std::strtoull(argv[3], nullptr, 10);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);

    auto fs = make_os_fs();
    OpenOptions o;
    o.auto_compact_bytes = 0;
    std::unique_ptr<Store> s;
    if (!Store::open(*fs, dir, o, s).is_ok()) return 1;
    for (std::size_t i = 0; i < records; i += 1000) {
        const Status st = s->transact([&](Transaction& tx) {
            for (std::size_t k = i; k < std::min(records, i + 1000); ++k) {
                Status p = tx.put("r", "record-" + std::to_string(k), Bytes(value_bytes, static_cast<std::uint8_t>(k)));
                if (!p.is_ok()) return p;
            }
            return Status::ok();
        });
        if (!st.is_ok()) {
            std::fprintf(stderr, "fill: %s\n", st.message().c_str());
            return 1;
        }
    }

    std::vector<double> idle;
    for (int k = 0; k < 200; ++k) {
        const auto t = Clock::now();
        if (!commit_one(*s, "idle-" + std::to_string(k), 64)) return 1;
        idle.push_back(ms_since(t));
    }

    auto t = Clock::now();
    if (!s->compact().is_ok()) return 1;
    const double inline_ms = ms_since(t);

    for (int k = 0; k < 200; ++k) {
        if (!commit_one(*s, "pre-" + std::to_string(k), 64)) return 1;
    }

    std::shared_ptr<Compaction> job;
    t = Clock::now();
    if (!s->begin_compaction(job).is_ok()) return 1;
    const double begin_ms = ms_since(t);

    std::atomic<bool> done{false};
    double build_ms = 0.0;
    bool built = false;
    std::thread worker([&] {
        const auto b = Clock::now();
        built = job->run().is_ok();
        build_ms = ms_since(b);
        done.store(true, std::memory_order_release);
    });
    std::vector<double> during;
    int n = 0;
    while (!done.load(std::memory_order_acquire)) {
        const auto c = Clock::now();
        if (!commit_one(*s, "during-" + std::to_string(n++), 64)) return 1;
        during.push_back(ms_since(c));
    }
    worker.join();
    if (!built) return 1;

    t = Clock::now();
    const Status fin = s->finish_compaction(job);
    const double finish_ms = ms_since(t);
    if (!fin.is_ok()) {
        std::fprintf(stderr, "finish: %s\n", fin.message().c_str());
        return 1;
    }
    std::printf("records %zu value_bytes %zu snapshot_bytes %llu\n", records, value_bytes,
                static_cast<unsigned long long>(job->snapshot_bytes()));
    std::printf("inline compact() on the committing thread: %.1f ms\n", inline_ms);
    std::printf("off-thread: begin %.3f ms (owner), build %.1f ms (worker), finish %.1f ms (owner, tail of %zu commits)\n",
                begin_ms, build_ms, finish_ms, during.size());
    std::printf("commit latency idle: p50 %.3f ms p99 %.3f ms max %.3f ms\n", percentile(idle, 0.5),
                percentile(idle, 0.99), percentile(idle, 1.0));
    std::printf("commit latency during build: p50 %.3f ms p99 %.3f ms max %.3f ms (%zu commits)\n",
                percentile(during, 0.5), percentile(during, 0.99), percentile(during, 1.0), during.size());
    if (!s->close().is_ok()) return 1;
    s.reset();
    std::unique_ptr<Store> check;
    if (!Store::open(*fs, dir, o, check).is_ok() || check->list("r").size() != records) return 1;
    std::printf("reopen ok: %zu records, seq %llu\n", check->list("r").size(),
                static_cast<unsigned long long>(check->seq()));
    (void)check->close();
    std::filesystem::remove_all(dir, ec);
    return 0;
}
