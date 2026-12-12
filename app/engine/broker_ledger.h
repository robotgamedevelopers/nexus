// Keep A7 independent of A6. The unified engine owns both, and shares
// the same mutex with its own sprint declarations.
#pragma once

#include "app/broker/ssh_github.h"
#include "app/jobs/jobs.h"

namespace nexus::app::engine {

class BrokerLedger final : public broker::WorkLedger {
public:
    BrokerLedger(jobs::OwnedLedger& ledger, std::mutex& mutex) : ledger_(ledger), mutex_(mutex) {}

    bool declare(const std::string& owner, const std::string& what, const std::string& until,
                 const std::string& stop, std::string& id, std::string& why) override {
        std::lock_guard<std::mutex> lock(mutex_);
        jobs::OwnedEntry entry;
        const auto status = ledger_.declare(owner, what, until, stop, entry);
        id = entry.id;
        why = status.what;
        return status.ok();
    }

    bool release(const std::string& owner, const std::string& id, std::string& why) override {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto status = ledger_.release(owner, id);
        why = status.what;
        return status.ok();
    }

    std::vector<broker::OwnedWorkItem> list(const std::string& owner) const override {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<broker::OwnedWorkItem> items;
        for (const auto& e : ledger_.list(owner)) {
            items.push_back({e.id, e.owner, e.what, e.until_spec, e.how_to_stop});
        }
        return items;
    }

    bool unconfirmed(const std::string& owner, const std::string& host,
                     std::string& id, std::string& why) override {
        std::lock_guard<std::mutex> lock(mutex_);
        jobs::OwnedEntry entry;
        const auto status = ledger_.note_ssh_job_unconfirmed(owner, host, entry);
        id = entry.id;
        why = status.what;
        return status.ok();
    }

    bool started(const std::string& owner, const std::string& host, const std::string& job,
                 std::string& id, std::string& why) override {
        std::lock_guard<std::mutex> lock(mutex_);
        jobs::OwnedEntry entry;
        // Only the observed job identity crosses the persistence boundary.
        const auto status = ledger_.note_ssh_job_started(owner, host, job, "", entry, "+2h");
        id = entry.id;
        why = status.what;
        return status.ok();
    }

    bool finished(const std::string& owner, const std::string& host, const std::string& job,
                  std::string& id, std::string& why) override {
        std::lock_guard<std::mutex> lock(mutex_);
        id.clear();
        why.clear();
        for (const auto& entry : ledger_.list(owner)) {
            if (!entry.ssh_job.empty() && entry.ssh_job == job && entry.ssh_host == host) {
                const auto status = ledger_.release(owner, entry.id);
                if (status.ok()) id = entry.id;
                why = status.what;
                return status.ok();
            }
        }
        return true;
    }

private:
    jobs::OwnedLedger& ledger_;
    std::mutex& mutex_;
};

}  // namespace nexus::app::engine
