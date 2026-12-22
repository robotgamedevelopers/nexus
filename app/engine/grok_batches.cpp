#include "app/engine/grok_batches.h"

#include "app/drivers/wall_spec.h"

#include <set>
#include <utility>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace nexus::app::engine {
namespace {

void close_fds(std::vector<int>& fds) {
#if !defined(_WIN32)
    for (int fd : fds) {
        if (fd >= 3) ::close(fd);
    }
#else
    (void)fds;
#endif
    fds.clear();
}

bool account_ok(const drivers::SessionConfig& cfg, const broker::CallerContext& caller) {
    if (cfg.account.empty() || caller.account.empty()) return true;
    return cfg.account == caller.account;
}

bool session_ok(const drivers::SessionConfig& cfg, const broker::CallerContext& caller) {
    if (caller.session_id.empty() || caller.session_id == "0") return true;
    return cfg.session_id == caller.session_id;
}

bool live_grok(const drivers::SessionSnapshot& snap, const broker::CallerContext& caller) {
    const drivers::SessionConfig& cfg = snap.config;
    return cfg.harness == drivers::Harness::Grok && cfg.ai_name == caller.ai_name && snap.driver_alive &&
           !snap.driver_down && account_ok(cfg, caller) && session_ok(cfg, caller);
}

std::set<std::string> worker_tools() {
    std::set<std::string> names;
    for (const drivers::EagerToolDef& tool : drivers::default_worker_eager_tools()) names.insert(tool.name);
    for (const char* name : {"nexus_asked", "nexus_rough_edge", "nexus_source", "nexus_ask_secret",
                             "project_shell", "nexus_child_batch"}) {
        names.insert(name);
    }
    return names;
}

}  // namespace

GrokBatchRegistry::Slot::~Slot() {
    runner.reset();
    host.reset();
    close_fds(preserve_fds);
}

GrokBatchRegistry::GrokBatchRegistry(drivers::DriverSessionManager& drivers, drivers::ProcessHost& host)
    : drivers_(drivers), proc_(host) {}

GrokBatchRegistry::~GrokBatchRegistry() { slots_.clear(); }

GrokBatchRegistry::Slot* GrokBatchRegistry::ensure(const drivers::SessionSnapshot& snap) {
    const std::string& id = snap.config.session_id;
    if (auto found = slots_.find(id); found != slots_.end()) return found->second.get();
    auto slot = std::make_unique<Slot>();
    drivers::HarnessLaunchSpec spec;
    const drivers::Status built = drivers_.grok_worker_launch(id, spec, slot->preserve_fds);
    if (!built.is_ok()) {
        close_fds(slot->preserve_fds);
        return nullptr;
    }
    std::string room = snap.config.project_dir.empty() ? snap.config.account_home : snap.config.project_dir;
    const unsigned max_sub = snap.config.max_subagents == 0 ? 1u : snap.config.max_subagents;
    slot->host = std::make_unique<drivers::grok_batch::ProcessGrokWorkerHost>(
        proc_, std::move(spec), room, std::nullopt, worker_tools(), slot->preserve_fds);
    slot->runner = std::make_unique<drivers::grok_batch::GrokBatchRunner>(max_sub, slot->host.get());
    slot->host->bind(slot->runner.get());
    slot->runner->attach_ledger(snap.config.account_home, id);
    Slot* raw = slot.get();
    slots_.emplace(id, std::move(slot));
    return raw;
}

drivers::grok_batch::GrokBatchRunner* GrokBatchRegistry::lookup(const broker::CallerContext& caller) {
    if (caller.is_child || caller.ai_name.empty()) return nullptr;
    const bool pinned = !caller.session_id.empty() && caller.session_id != "0";
    const drivers::SessionSnapshot* match = nullptr;
    for (const std::string& id : drivers_.session_ids()) {
        const drivers::SessionSnapshot* snap = drivers_.session(id);
        if (snap == nullptr || !live_grok(*snap, caller)) continue;
        if (pinned) {
            match = snap;
            break;
        }
        if (match != nullptr) return nullptr;
        match = snap;
    }
    if (match == nullptr) return nullptr;
    Slot* slot = ensure(*match);
    return slot == nullptr ? nullptr : slot->runner.get();
}

void GrokBatchRegistry::pump() {
    std::vector<std::string> drop;
    for (auto& item : slots_) {
        const drivers::SessionSnapshot* snap = drivers_.session(item.first);
        Slot& slot = *item.second;
        if (snap == nullptr || !snap->driver_alive || snap->driver_down) {
            if (slot.runner) slot.runner->stop();
            if (slot.host) slot.host->pump(0);
            drop.push_back(item.first);
            continue;
        }
        if (slot.host) slot.host->pump(0);
        if (slot.runner) slot.runner->poll();
    }
    for (const std::string& id : drop) slots_.erase(id);
}

}  // namespace nexus::app::engine
