#pragma once

#include "app/broker/ssh_github.h"
#include "app/jobs/jobs.h"
#include "app/store/store.h"

namespace nexus::app::engine {

// Five thin A2 Store-backed persistence adapters for Layer A6 (app/jobs).
// Keeps app/jobs/ standalone with zero link edge to nexus_app_store.

class A2EndedWorkStore final : public jobs::EndedWorkStore {
public:
    explicit A2EndedWorkStore(store::Store& store) noexcept : store_(store) {}
    core::platform::Status load_all(std::vector<jobs::EndedSessionState>& out) override;
    core::platform::Status upsert(const jobs::EndedSessionState& state) override;

private:
    store::Store& store_;
};

class A2JobStore final : public jobs::JobStore {
public:
    explicit A2JobStore(store::Store& store) noexcept : store_(store) {}
    core::platform::Status load(std::uint64_t& next_id, std::vector<jobs::JobRecord>& records) override;
    core::platform::Status save_next_id(std::uint64_t next_id) override;
    core::platform::Status upsert(const jobs::JobRecord& record) override;

private:
    store::Store& store_;
};

class A2TimerStore final : public jobs::TimerStore {
public:
    explicit A2TimerStore(store::Store& store) noexcept : store_(store) {}
    core::platform::Status load(std::uint64_t& next_id, std::vector<jobs::TimerEntry>& timers,
                                std::vector<jobs::TimerReceipt>& receipts) override;
    core::platform::Status save_meta(std::uint64_t next_id) override;
    core::platform::Status upsert_timer(const jobs::TimerEntry& timer) override;
    core::platform::Status record_receipt(const jobs::TimerReceipt& receipt) override;

private:
    store::Store& store_;
};

class A2OwnedStore final : public jobs::OwnedStore {
public:
    explicit A2OwnedStore(store::Store& store) noexcept : store_(store) {}
    core::platform::Status load(std::uint64_t& next_id, std::vector<jobs::OwnedEntry>& entries) override;
    core::platform::Status save_meta(std::uint64_t next_id) override;
    core::platform::Status upsert(const jobs::OwnedEntry& entry) override;
    core::platform::Status remove(const std::string& owner, const std::string& id) override;

private:
    store::Store& store_;
};

// nexus_own on the server's stored ledger, which the importer fills with what the AIs had declared in v1. On the engine's
// loop, as every broker call. A sprint claim (OwnedEntry::origin) is listed, and only the sprint takes it back.
class StoredOwnedWork final : public broker::OwnedWorkHost {
public:
    StoredOwnedWork(jobs::OwnedLedger& ledger, jobs::Clock& clock) noexcept : ledger_(ledger), clock_(clock) {}
    bool declare(const std::string& ai_name, const std::string& what, const std::string& until, const std::string& how_to_stop,
                 std::string& out_id, std::string& why, std::uint64_t session) override;
    bool release(const std::string& ai_name, const std::string& id, std::string& why) override;
    std::vector<broker::OwnedWorkItem> list(const std::string& ai_name) override;

private:
    jobs::OwnedLedger& ledger_;
    jobs::Clock& clock_;
};

class A2ReserveStore final : public jobs::ReserveStore {
public:
    explicit A2ReserveStore(store::Store& store) noexcept : store_(store) {}
    core::platform::Status load(int& capacity, std::vector<jobs::ReserveLease>& leases) override;
    core::platform::Status save(int capacity, const std::vector<jobs::ReserveLease>& leases) override;

private:
    store::Store& store_;
};

}  // namespace nexus::app::engine
