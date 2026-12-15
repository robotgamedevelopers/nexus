#pragma once

#include <functional>
#include <mutex>
#include <string>
#include <vector>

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

class A2ReserveStore final : public jobs::ReserveStore {
public:
    explicit A2ReserveStore(store::Store& store) noexcept : store_(store) {}
    core::platform::Status load(int& capacity, std::vector<jobs::ReserveLease>& leases) override;
    core::platform::Status save(int capacity, const std::vector<jobs::ReserveLease>& leases) override;

private:
    store::Store& store_;
};

// nexus_own's ledger for the broker (broker::OwnedWorkHost): the engine's durable A6 OwnedLedger and EndedWorkTracker,
// so a declaration lasts across restarts and swaps, and what the engine declares itself shows in nexus_own list.
// `belongs(session_id, ai)` says whether an ended-work session is the AI's (each AI sees and releases only its own);
// `mu`, when given, is the mutex the engine holds around its own calls to the ledger and tracker.
class A6OwnedWorkHost final : public broker::OwnedWorkHost {
public:
    using Belongs = std::function<bool(const std::string& session_id, const std::string& ai_name)>;
    // presence(ai): how the AI's presence reads ("off duty until ..."); empty or unset: "on duty".
    using Presence = std::function<std::string(const std::string& ai_name)>;
    A6OwnedWorkHost(jobs::OwnedLedger& ledger, jobs::EndedWorkTracker* ended, Belongs belongs,
                    std::mutex* mu = nullptr, Presence presence = {})
        : ledger_(ledger), ended_(ended), belongs_(std::move(belongs)), presence_(std::move(presence)),
          mu_(mu != nullptr ? mu : &own_mu_) {}

    bool declare(const std::string& ai_name, const std::string& what, const std::string& until,
                 const std::string& how_to_stop, broker::OwnedWorkItem& out, std::string& why) override;
    bool release(const std::string& ai_name, const std::string& id, broker::OwnedWorkItem& released,
                 std::string& why) override;
    std::vector<broker::OwnedWorkItem> list(const std::string& ai_name) override;
    std::vector<broker::EndedWorkNotice> ended_work(const std::string& ai_name) override;
    std::vector<broker::EndedWorkNotice> release_ended_work(const std::string& ai_name, std::uint64_t notice_id,
                                                            std::string& why) override;
    std::string presence_line(const std::string& ai_name) override;

private:
    jobs::OwnedLedger& ledger_;
    jobs::EndedWorkTracker* ended_;
    Belongs belongs_;
    Presence presence_;
    std::mutex own_mu_;
    std::mutex* mu_;
};

}  // namespace nexus::app::engine
