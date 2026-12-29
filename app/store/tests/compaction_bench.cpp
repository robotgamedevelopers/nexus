// Synthetic production Store benchmark. Run against a fresh directory on the volume under test.
#include "store.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
namespace fs = std::filesystem;
namespace st = nexus::app::store;
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
using namespace std::chrono_literals;

constexpr std::uint64_t kMiB = 1024 * 1024;
constexpr std::uint64_t kDefaultSnapshot = 828500000;
constexpr std::size_t kCellBytes = 4096;
constexpr int kCellsPerCommit = 4;
constexpr int kAfterCommits = 16;
const std::string kReadKey = "0";

void require(bool ok, std::string_view why) {
    if (!ok) throw std::runtime_error(std::string(why));
}

void check(const st::Status& status) {
    if (!status.is_ok()) throw std::runtime_error(status.message());
}

double milliseconds(Time first, Time last = Clock::now()) {
    return std::chrono::duration<double, std::milli>(last - first).count();
}

// Fill with deterministic, non-sparse data that does not compress into a small fixture.
st::Bytes fill(std::size_t bytes, st::Rng& rng) {
    st::Bytes data(bytes);
    for (std::size_t i = 0; i < bytes; i += sizeof(std::uint64_t)) {
        const auto value = rng.next();
        std::memcpy(data.data() + i, &value, std::min(sizeof(value), bytes - i));
    }
    return data;
}

std::uint64_t directory_bytes(const fs::path& dir) {
    std::uint64_t bytes = 0;
    for (const auto& file : fs::directory_iterator(dir)) {
        if (file.is_regular_file()) bytes += file.file_size();
    }
    return bytes;
}

void observe_disk(const char* phase, const fs::path& dir, const st::Store& store) {
    std::cout << phase << " snapshot_bytes=" << fs::file_size(dir / "snapshot")
              << " log_bytes=" << store.log_bytes() << " store_file_bytes=" << directory_bytes(dir) << '\n';
}

void open_store(st::Fs& disk, const fs::path& dir, const st::OpenOptions& options,
                std::unique_ptr<st::Store>& store, const char* metric) {
    st::RecoveryReport report;
    const auto start = Clock::now();
    check(st::Store::open(disk, dir.string(), options, store, &report));
    const auto elapsed = milliseconds(start);
    require(report.truncated_tail_bytes == 0 && report.notice.empty(), "unexpected damage during synthetic open");
    std::cout << metric << " ms=" << elapsed << " replayed_batches=" << report.replayed_batches
              << " snapshot_seq=" << report.snapshot_seq << " recovered_seq=" << report.recovered_seq << '\n';
}

void close_store(std::unique_ptr<st::Store>& store) {
    check(store->close());
    store.reset();
}

void seed(st::Store& store, std::uint64_t live_bytes, std::size_t prime_size, st::Rng& rng) {
    require(live_bytes >= prime_size + kCellBytes * kCellsPerCommit, "fixture target too small");
    std::uint64_t left = live_bytes - prime_size - kCellBytes * kCellsPerCommit;
    check(store.transact([&](st::Transaction& tx) {
        check(tx.put("prime", "0", fill(prime_size, rng)));
        for (int cell = 0; cell < kCellsPerCommit; ++cell)
            check(tx.put("hot", std::to_string(cell), fill(kCellBytes, rng)));
        return st::Status::ok();
    }));
    std::uint64_t index = 0;
    while (left != 0) {
        check(store.transact([&](st::Transaction& tx) {
            for (int i = 0; i < 4 && left != 0; ++i) {
                const auto size = std::min(left, kMiB);
                check(tx.put("bulk", std::to_string(index++), fill(static_cast<std::size_t>(size), rng)));
                left -= size;
            }
            return st::Status::ok();
        }));
    }
}

// Build almost the full proposed journal cheaply before switching to 16 KiB timed commits.
// Rewriting one bounded record makes real, replayable journal traffic without enlarging the live set.
void prime_log(st::Store& store, std::uint64_t threshold, std::size_t prime_size, st::Rng& rng) {
    const auto start = Clock::now();
    std::uint64_t bytes = store.log_bytes();
    unsigned commits = 0;
    while (threshold - bytes > kMiB + 4096) {
        const auto size = std::min<std::uint64_t>(prime_size, threshold - bytes - kMiB);
        check(store.transact([&](st::Transaction& tx) {
            return tx.put("prime", "0", fill(static_cast<std::size_t>(size), rng));
        }));
        const auto next = store.log_bytes();
        require(next > bytes && next < threshold, "unexpected log rotation while priming");
        bytes = next;
        ++commits;
    }
    std::cout << "prime ms=" << milliseconds(start) << " commits=" << commits << " log_bytes=" << bytes << '\n';
}

struct ReadSample {
    Time start;
    Time finish;
};

struct Reader {
    explicit Reader(st::Store& store) : worker([this, &store] {
        st::Bytes bytes;
        while (!stop.load(std::memory_order_relaxed)) {
            const auto start = Clock::now();
            const bool found = store.try_get_bytes("hot", kReadKey, bytes);
            const auto finish = Clock::now();
            if (!found || bytes.size() != kCellBytes) invalid = true;
            samples.push_back({start, finish});
            std::this_thread::sleep_for(1ms);
        }
    }) {}
    ~Reader() { join(); }
    void join() {
        stop.store(true, std::memory_order_relaxed);
        if (worker.joinable()) worker.join();
    }

    std::atomic<bool> stop{false};
    bool invalid = false;
    std::vector<ReadSample> samples;
    std::thread worker;
};

void summary(const char* metric, std::vector<double> values) {
    std::sort(values.begin(), values.end());
    std::cout << metric << " n=" << values.size();
    if (!values.empty()) {
        const auto quantile = [&](std::size_t pct) { return values[(values.size() * pct + 99) / 100 - 1]; };
        std::cout << " p50_ms=" << quantile(50) << " p95_ms=" << quantile(95)
                  << " p99_ms=" << quantile(99) << " max_ms=" << values.back();
    }
    std::cout << '\n';
}

void run_timed(st::Store& store, std::uint64_t threshold, st::Rng& rng) {
    std::uint64_t log_after = store.log_bytes();
    require(log_after < threshold, "timed run must begin below threshold");
    Time durable;
    Time compact_return;
    // The single watcher runs on the writer after durability and immediately before automatic compaction.
    const auto watch = store.watch({"hot", kReadKey}, [&](const st::WatchBatch&) { durable = Clock::now(); });
    Reader reader(store);
    std::this_thread::sleep_for(25ms);
    std::vector<double> before, during, after;
    // Bound exit if no compaction succeeds, including a healthy Store that refused optional compaction.
    const auto commit_limit = (threshold - log_after) / (kCellBytes * kCellsPerCommit) + 2;
    std::uint64_t peak_log = log_after;
    std::uint64_t trigger_delta = 0;
    for (std::uint64_t n = 0; n < commit_limit + kAfterCommits; ++n) {
        auto tx = store.begin();
        for (int cell = 0; cell < kCellsPerCommit; ++cell)
            check(tx->put("hot", std::to_string(cell), fill(kCellBytes, rng)));
        durable = {};
        const auto start = Clock::now();
        check(tx->commit());
        const auto finish = Clock::now();
        require(durable != Time{}, "missing durable watch");
        const auto old_log = log_after;
        log_after = store.log_bytes();
        if (log_after < old_log) {
            require(during.empty() && log_after == 0 && trigger_delta != 0, "unexpected journal rotation");
            // The fixed-key, fixed-size timed commits have constant encoded length.
            peak_log = std::max(peak_log, old_log + trigger_delta);
            require(peak_log >= threshold, "rotation below selected threshold");
            during.push_back(milliseconds(start, finish));
            compact_return = finish;
            std::cout << "automatic_compactions=1 threshold_bytes=" << threshold
                      << " trigger_log_before_bytes=" << old_log << " trigger_log_bytes=" << peak_log
                      << " trigger_log_after_bytes=" << log_after
                      << " durable_commit_ms=" << milliseconds(start, durable)
                      << " compaction_window_ms=" << milliseconds(durable, finish) << '\n';
            // Save the window start separately from successive watch calls.
            break;
        }
        require(log_after < threshold, "automatic compaction did not rotate the journal");
        trigger_delta = log_after - old_log;
        peak_log = std::max(peak_log, log_after);
        before.push_back(milliseconds(start, finish));
    }
    require(!during.empty() && !store.failed(), "no successful automatic compaction");
    const auto compact_start = durable;
    for (int n = 0; n < kAfterCommits; ++n) {
        auto tx = store.begin();
        for (int cell = 0; cell < kCellsPerCommit; ++cell)
            check(tx->put("hot", std::to_string(cell), fill(kCellBytes, rng)));
        const auto start = Clock::now();
        check(tx->commit());
        after.push_back(milliseconds(start));
        const auto next = store.log_bytes();
        require(next > log_after && next < threshold, "unexpected rotation after the measured trigger");
        log_after = next;
    }
    std::this_thread::sleep_for(25ms);
    reader.join();
    store.unwatch(watch);
    require(!reader.invalid, "concurrent reader saw a missing or incorrect record");

    summary("commit_before", std::move(before));
    summary("commit_trigger", std::move(during));
    summary("commit_after", std::move(after));
    std::vector<double> reads_before, reads_during, reads_after;
    for (const auto& read : reader.samples) {
        const double duration = milliseconds(read.start, read.finish);
        if (read.finish <= compact_start) reads_before.push_back(duration);
        else if (read.start < compact_return) reads_during.push_back(duration);
        else reads_after.push_back(duration);
    }
    summary("read_before", std::move(reads_before));
    summary("read_overlapping_compaction_window", std::move(reads_during));
    summary("read_after", std::move(reads_after));
}

std::uint64_t byte_argument(std::string_view text) {
    std::uint64_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    require(result.ec == std::errc{} && result.ptr == text.data() + text.size() &&
            value >= kMiB && value <= 1024 * kMiB, "snapshot target must be decimal bytes in [1 MiB, 1 GiB]");
    return value;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || argc > 4) {
            std::cerr << "usage: app_store_compaction_bench NEW_DIRECTORY [baseline|snapshot] [SNAPSHOT_TARGET_BYTES]\n";
            return 2;
        }
        const std::string_view mode = argc >= 3 ? argv[2] : "baseline";
        require(mode == "baseline" || mode == "snapshot", "mode must be baseline or snapshot");
        const auto target = argc == 4 ? byte_argument(argv[3]) : kDefaultSnapshot;
        const fs::path dir = fs::absolute(argv[1]);
        require(fs::create_directory(dir), "provide a new directory with an existing parent");

        std::cout << std::fixed << std::setprecision(3);
        auto disk = st::make_os_fs();
        st::Rng rng(20261228);
        const auto live_bytes = target / 2;  // live plus history/floor records
        const auto prime_size = static_cast<std::size_t>(std::min(8 * kMiB, live_bytes / 16));
        std::unique_ptr<st::Store> store;
        st::OpenOptions seed_options;
        seed_options.auto_compact_bytes = 0;
        open_store(*disk, dir, seed_options, store, "create");
        const auto seed_start = Clock::now();
        seed(*store, live_bytes, prime_size, rng);
        std::cout << "seed ms=" << milliseconds(seed_start) << " live_payload_bytes=" << live_bytes
                  << " log_bytes=" << store->log_bytes() << " store_file_bytes=" << directory_bytes(dir) << '\n';
        const auto snapshot_start = Clock::now();
        check(store->compact());
        std::cout << "seed_compact ms=" << milliseconds(snapshot_start) << '\n';
        observe_disk("seed_compacted", dir, *store);
        close_store(store);

        st::OpenOptions run_options;
        run_options.create_if_missing = false;
        if (mode == "snapshot")
            run_options.auto_compact_bytes = std::max<std::uint64_t>(run_options.auto_compact_bytes,
                                                                    fs::file_size(dir / "snapshot"));
        std::cout << "mode=" << mode << " requested_snapshot_bytes=" << target
                  << " threshold_bytes=" << run_options.auto_compact_bytes << '\n';
        open_store(*disk, dir, run_options, store, "reopen_seed");
        if (mode == "snapshot") {
            prime_log(*store, run_options.auto_compact_bytes, prime_size, rng);
            observe_disk("before_full_log_reopen", dir, *store);
            close_store(store);
            open_store(*disk, dir, run_options, store, "reopen_near_threshold");
        }
        run_timed(*store, run_options.auto_compact_bytes, rng);
        observe_disk("after_compaction_and_tail", dir, *store);
        const auto final_seq = store->seq();
        const auto last = store->get("hot", kReadKey);
        require(last.has_value(), "missing final value");
        close_store(store);
        open_store(*disk, dir, run_options, store, "reopen_after_compaction");
        const auto reopened = store->get("hot", kReadKey);
        require(store->seq() == final_seq && reopened && reopened->value == last->value,
                "reopen did not preserve the measured writes");
        close_store(store);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "store compaction benchmark: " << error.what() << '\n';
        return 1;
    }
}
