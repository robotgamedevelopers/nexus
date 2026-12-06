// Concrete Core adapters binding Layer 7 Supervisor to L3 (record), L4 (link), L5 (held), and L6 (interface).
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "held/held.h"
#include "interface/interface.h"
#include "link/link.h"
#include "record/record.h"
#include "supervisor/supervisor.h"

namespace nexus::core::supervisor {

class CoreRecordStoreAdapter final : public RecordStore {
public:
    explicit CoreRecordStoreAdapter(std::string root) : root_(std::move(root)) {}
    Status load(SupervisorRecord& out) override;
    Status save(const SupervisorRecord& record) override;
private:
    std::string root_;
};

class CoreHeldTableAdapter final : public held::HeldTable {
public:
    explicit CoreHeldTableAdapter(std::string root) : root_(std::move(root)) {}
    Status load(held::HeldSnapshot& out) override;
    Status save_meta(held::HeldId next_id, held::Epoch core_epoch) override;
    Status upsert(const held::HeldRecord& record) override;
    Status remove(held::HeldId id) override;
private:
    std::string root_;
};

class CoreHeldHostAdapter final : public HeldHost {
public:
    explicit CoreHeldHostAdapter(held::Manager& mgr) : mgr_(mgr) {}
    std::vector<std::string> list_held() const override;
    Status lend_to(PairId pair) override;
    Status activate(PairId pair) override;
    void revoke(PairId pair) override;
    PairId active_pair() const { return active_pair_; }
    const std::vector<platform::Handle>* pair_handles(PairId pair) const;
private:
    held::Manager& mgr_;
    PairId active_pair_ = 0;
    std::map<PairId, std::vector<platform::Handle>> lent_handles_;
};

class InterfaceAppPeer final : public AppPeer {
public:
    using LaunchFn = std::function<Status(PairId, const std::string&, const std::string&, const std::vector<std::uint8_t>&,
                                          platform::Handle, platform::Handle)>;
    using StopFn = std::function<void(PairId)>;
    using HandoverFn = std::function<Status(PairId, std::vector<std::uint8_t>&)>;

    InterfaceAppPeer(LaunchFn launcher, StopFn stopper = {}, HandoverFn handover_fn = {},
                     interface::Limits limits = interface::Limits{})
        : launcher_(std::move(launcher)), stopper_(std::move(stopper)),
          handover_fn_(std::move(handover_fn)), limits_(limits) {}

    Status start_pair(PairId pair, const std::string& build_id, const std::string& app_dir,
                      const std::vector<std::uint8_t>& handover) override;
    Status stop_pair(PairId pair) override;
    Status request_handover(PairId pair, std::vector<std::uint8_t>& out) override;
    void send_frame_tick(PairId pair, std::uint64_t frame_seq) override;
    void switch_presentation(PairId active_pair, std::uint64_t surface_handle, std::uint64_t frame_seq) override;
    void set_idle(PairId pair, bool idle) override;
    void poll_events(std::vector<AppEvent>& out) override;

    Status step_receive(PairId pair, AppRole role, AppEvent& out_ev);
    void enqueue_events(std::vector<AppEvent>& events);
    Status send_handover_prompt(PairId pair);
    Status send_channel_data(PairId pair, AppRole role, const std::string& name, const std::vector<std::uint8_t>& data);
    Status send_input(PairId pair, const interface::Input& input);

    PairId presented_pair() const { return presented_pair_; }
    std::uint64_t presented_surface() const { return presented_surface_; }
    std::uint64_t switch_count() const { return switch_count_; }

private:
    struct RoleLink {
        platform::Handle conn;
        interface::Session session{interface::Role::core};
        bool hello_done = false;
    };
    struct PairState {
        RoleLink server;
        RoleLink window;
        bool idle = false;
    };

    LaunchFn launcher_;
    StopFn stopper_;
    HandoverFn handover_fn_;
    interface::Limits limits_;
    std::map<PairId, PairState> pairs_;
    std::vector<AppEvent> events_;
    PairId presented_pair_ = 0;
    std::uint64_t presented_surface_ = 0;
    std::uint64_t switch_count_ = 0;
};

class LinkChannelBridge {
public:
    explicit LinkChannelBridge(link::Session& session) : session_(session) {}
    link::Status forward_to_app(link::ChannelId id, InterfaceAppPeer& peer, PairId pair, const std::string& ch_name);
private:
    link::Session& session_;
};

}  // namespace nexus::core::supervisor
