// Store compaction off the owner's thread (roadmap row 3.6, t-sp-loop, part "compaction"; audit 06 M8 and M9).
//
// Store::compact() encodes the whole store and writes and syncs the snapshot while it holds the store's lock, on the
// thread that called it; a commit that passes auto_compact_bytes called it in line, so on the engine every such commit
// stopped the one event loop for as long as the whole store took to encode and write. Here the work is split so the
// owner thread does only what is proportional to the commits made meanwhile:
//
//   begin    (owner, O(1), under the store's lock) The journal marks its durable end: seq S and the log's length B.
//            From then on every committed batch is also kept in memory as the tail. Store state is untouched.
//   run      (any thread) Reads the snapshot and the log's first B bytes, and replays them into a private Store
//            object of its own exactly as open does, so it holds the state at S without reading the live store.
//            Those bytes do not change while the mark stands: the log only grows, and only a compaction replaces it.
//            The snapshot is encoded from that private state and written, synced, to snapshot.tmp.
//   finish   (owner, under the store's lock) snapshot.tmp becomes the snapshot (the old log still holds every batch);
//            the tail is written, synced, as log.new; the old floor goes, durably, since it names the old log's
//            length; log.new becomes the log; a floor protects the new log. A crash between any two steps opens to
//            the same records (models/AppStoreCompaction.tla, checked against the real code by tests/
//            store_compaction_walk.cpp).
//
// What the store guarantees while a compaction is out:
//   - Readers and writers go on as before: the store's lock is never held while the snapshot is built.
//   - One compaction at a time. A job abandoned while its build runs keeps the slot until the build ends, so two
//     builds never write snapshot.tmp at once; close() asks a running build to stop and waits for it to end.
//   - A run that fails, stops or is abandoned changes nothing but snapshot.tmp, which every open removes.
//   - The single-owner lock is the store's, held by the process for the whole time; the build never takes it.
#include "store.h"

#include <algorithm>
#include <exception>

namespace nexus::app::store {

const char* compaction_phase_name(Compaction::Phase phase) {
    switch (phase) {
    case Compaction::Phase::Queued:
        return "queued";
    case Compaction::Phase::Building:
        return "building";
    case Compaction::Phase::Built:
        return "built";
    case Compaction::Phase::Failed:
        return "failed";
    case Compaction::Phase::Stopped:
        return "stopped";
    }
    return "unknown";
}

Compaction::Compaction(Private, Fs& fs, std::string dir, OpenOptions opts, std::uint64_t at_seq,
                       std::uint64_t marked_bytes, std::uint64_t max_payload)
    : fs_(fs),
      dir_(std::move(dir)),
      opts_(std::move(opts)),
      seq_(at_seq),
      log_bytes_(marked_bytes),
      max_payload_(max_payload) {}

Compaction::Phase Compaction::phase() const {
    std::lock_guard<std::mutex> g(mu_);
    return phase_;
}

bool Compaction::abandoned() const {
    std::lock_guard<std::mutex> g(mu_);
    return abandoned_;
}

Status Compaction::result() const {
    std::lock_guard<std::mutex> g(mu_);
    return result_;
}

std::uint64_t Compaction::snapshot_bytes() const {
    std::lock_guard<std::mutex> g(mu_);
    return snapshot_bytes_;
}

bool Compaction::backs_off() const {
    std::lock_guard<std::mutex> g(mu_);
    return backs_off_;
}

bool Compaction::stop_requested(const std::atomic<bool>* cancel) const {
    return stop_.load(std::memory_order_acquire) ||
           (cancel != nullptr && cancel->load(std::memory_order_acquire));
}

bool Compaction::abandon() {
    std::lock_guard<std::mutex> g(mu_);
    abandoned_ = true;
    stop_.store(true, std::memory_order_release);
    if (phase_ == Phase::Queued) {
        phase_ = Phase::Stopped;
        result_ = Status::refused("compaction of " + dir_ + " was abandoned before it ran");
    }
    return phase_ != Phase::Building;
}

void Compaction::wait_until_not_building() {
    std::unique_lock<std::mutex> g(mu_);
    idle_cv_.wait(g, [&] { return phase_ != Phase::Building; });
}

Status Compaction::run(const std::atomic<bool>* cancel) {
    {
        std::lock_guard<std::mutex> g(mu_);
        if (phase_ != Phase::Queued) {
            return Status::refused("compaction of " + dir_ + " already ran or was abandoned");
        }
        phase_ = Phase::Building;
    }
    Status st = Status::ok();
    try {
        st = build(cancel);
    } catch (const std::exception& e) {
        // Out of memory on a large store: the slot must still come free.
        st = Status::failed("compaction of " + dir_ + " threw: " + e.what());
    }
    const bool stopped = stop_requested(cancel);
    if (!st.is_ok()) {
        // Only this build writes snapshot.tmp while it holds the slot; open removes it too.
        (void)fs_.remove(dir_ + "/snapshot.tmp");
    }
    {
        std::lock_guard<std::mutex> g(mu_);
        phase_ = st.is_ok() ? Phase::Built : Phase::Failed;
        result_ = st;
        backs_off_ = !st.is_ok() && !stopped;
    }
    idle_cv_.notify_all();
    return st;
}

Status Compaction::build(const std::atomic<bool>* cancel) {
    const auto stopped = [&]() {
        return Status::refused("compaction of " + dir_ + " at seq " + std::to_string(seq_) + " was stopped");
    };
    Journal::Recovery base;
    Status rb = Journal::read_compaction_base(fs_, dir_, opts_.manifest.store_major, log_bytes_, base);
    if (!rb.is_ok()) return rb;
    if (stop_requested(cancel)) return stopped();

    Bytes payload;
    std::uint16_t min_reader = opts_.manifest.min_reader_major;
    {
        // The same steps Store::open takes over the same bytes: the private store holds the live state at seq_.
        Store shadow(fs_, dir_, opts_, nullptr);
        if (!base.snapshot_payload.empty()) {
            Status ds = shadow.decode_snapshot(base.snapshot_payload);
            if (!ds.is_ok()) return ds;
            base.snapshot_payload = Bytes{};
        }
        shadow.seq_ = base.snapshot_seq;
        for (auto& b : base.batches) {
            if (stop_requested(cancel)) return stopped();
            Status ab = shadow.apply_batch_bytes(b.seq, b.payload, nullptr);
            if (!ab.is_ok()) return ab;
            b.payload = Bytes{};
        }
        if (shadow.seq_ != seq_) {
            return Status::failed("compaction of " + dir_ + ": replay ended at seq " + std::to_string(shadow.seq_) +
                                  ", not the marked seq " + std::to_string(seq_));
        }
        if (stop_requested(cancel)) return stopped();
        payload = shadow.encode_snapshot();
        for (const auto& [k, v] : shadow.disk_kinds_) {
            (void)k;
            min_reader = std::max(min_reader, v.min_reader_major);
        }
    }
    if (payload.size() > max_payload_) {
        return Status::refused("snapshot payload (" + std::to_string(payload.size()) + " bytes) exceeds limit (" +
                               std::to_string(max_payload_) + ")");
    }
    if (stop_requested(cancel)) return stopped();
    Status wt = Journal::write_snapshot_tmp(fs_, dir_, seq_, min_reader, payload);
    if (!wt.is_ok()) return wt;
    if (stop_requested(cancel)) return stopped();
    std::lock_guard<std::mutex> g(mu_);
    snapshot_bytes_ = payload.size();
    return Status::ok();
}

bool Store::reclaim_compaction_unlocked() {
    if (compaction_ == nullptr) return true;
    if (!compaction_->abandoned() || compaction_->phase() == Compaction::Phase::Building) return false;
    release_compaction_unlocked();
    return true;
}

void Store::release_compaction_unlocked() {
    if (compaction_ != nullptr && compaction_->backs_off()) back_off_compaction_unlocked();
    compaction_.reset();
    journal_.clear_compaction_mark();
}

void Store::back_off_compaction_unlocked() {
    compact_at_ = journal_.log_bytes() + opts_.auto_compact_bytes;
}

Status Store::begin_compaction(std::shared_ptr<Compaction>& out) {
    out.reset();
    std::lock_guard<std::mutex> g(mu_);
    if (closed_) {
        return Status::refused("store " + dir_ + " is closed");
    }
    if (failed_) {
        return Status::failed("store " + dir_ + ": earlier write/sync failed");
    }
    if (opts_.read_only) {
        return Status::refused("store " + dir_ + " is read-only");
    }
    if (!reclaim_compaction_unlocked()) {
        return Status::refused("store " + dir_ + ": a compaction is already running");
    }
    if (lock_ != nullptr) {
        Status al = lock_->alive();
        if (!al.is_ok()) {
            failed_ = true;
            return al;
        }
    }
    std::uint64_t marked_seq = 0;
    std::uint64_t marked_bytes = 0;
    Status mk = journal_.mark_compaction(marked_seq, marked_bytes);
    if (!mk.is_ok()) return mk;
    if (marked_seq != seq_) {
        journal_.clear_compaction_mark();
        return Status::failed("store " + dir_ + ": journal is at seq " + std::to_string(marked_seq) +
                              ", memory at " + std::to_string(seq_));
    }
    compaction_ = std::make_shared<Compaction>(Compaction::Private{}, fs_, dir_, opts_, marked_seq, marked_bytes,
                                               journal_.max_payload());
    out = compaction_;
    return Status::ok();
}

Status Store::finish_compaction(const std::shared_ptr<Compaction>& job) {
    std::lock_guard<std::mutex> g(mu_);
    if (job == nullptr || job != compaction_) {
        return Status::refused("store " + dir_ + ": that compaction is not this store's current one");
    }
    const Compaction::Phase phase = job->phase();
    if (phase == Compaction::Phase::Queued || phase == Compaction::Phase::Building) {
        return Status::refused("store " + dir_ + ": the compaction at seq " + std::to_string(job->seq()) +
                               " has not finished building");
    }
    if (phase != Compaction::Phase::Built || job->abandoned()) {
        release_compaction_unlocked();
        const Status r = job->result();
        return r.is_ok() ? Status::refused("store " + dir_ + ": the compaction was abandoned") : r;
    }
    compaction_.reset();
    if (failed_) {
        journal_.clear_compaction_mark();
        return Status::failed("store " + dir_ + ": earlier write/sync failed");
    }
    if (lock_ != nullptr) {
        Status al = lock_->alive();
        if (!al.is_ok()) {
            failed_ = true;
            journal_.clear_compaction_mark();
            return al;
        }
    }
    Status ps = journal_.publish_compaction(job->seq());
    if (!ps.is_ok() && journal_.failed()) {
        failed_ = true;
    }
    if (ps.is_ok()) {
        compact_at_ = 0;
    } else {
        back_off_compaction_unlocked();
    }
    return ps;
}

void Store::abandon_compaction(const std::shared_ptr<Compaction>& job) {
    if (job == nullptr) return;
    const bool idle = job->abandon();
    std::lock_guard<std::mutex> g(mu_);
    if (idle && job == compaction_) release_compaction_unlocked();
}

std::shared_ptr<Compaction> Store::current_compaction() const {
    std::lock_guard<std::mutex> g(mu_);
    return compaction_;
}

std::uint64_t Store::compaction_due_at() const {
    std::lock_guard<std::mutex> g(mu_);
    return opts_.auto_compact_bytes == 0 ? 0 : std::max(opts_.auto_compact_bytes, compact_at_);
}

void Store::set_compaction_runner(CompactionRunner runner) {
    std::lock_guard<std::mutex> g(mu_);
    compaction_runner_ = std::move(runner);
}

Status Store::auto_compact() {
    CompactionRunner runner;
    {
        std::lock_guard<std::mutex> g(mu_);
        runner = compaction_runner_;
    }
    if (!runner) {
        {
            std::lock_guard<std::mutex> g(mu_);
            if (compaction_ != nullptr && !reclaim_compaction_unlocked()) {
                return Status::refused("store " + dir_ + ": a compaction is already running");
            }
        }
        const Status st = compact();
        std::lock_guard<std::mutex> g(mu_);
        if (st.is_ok()) {
            compact_at_ = 0;
        } else if (!failed_ && !closed_) {
            back_off_compaction_unlocked();
        }
        return st;
    }
    std::shared_ptr<Compaction> job;
    Status bs = begin_compaction(job);
    if (!bs.is_ok()) return bs;
    if (!runner(job)) {
        abandon_compaction(job);
        return Status::refused("store " + dir_ + ": the compaction runner did not take the job");
    }
    return Status::ok();
}

} // namespace nexus::app::store
