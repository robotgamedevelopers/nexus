// nexus core, layer 5: held processes (docs/design/nexus-2.md, "Held processes"). Plain C++17 over layer 1 and
// layer 2; held to its rules by core/models/CoreHeld.tla, and bound to it by core/tests/held_walk.cpp.
//
// Held children (AI driver sessions, PTYs, helpers) are spawned by core with NEXUS_CORE_HELD stamped in their
// environment and core-held channel handles, lent to the active application server across swaps and crashes without
// killing any child, reaped once, retired cleanly to close handles, and never adopted by stale PID after restart.
#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "boot/boot.h"
#include "platform/platform.h"

namespace nexus::core::held {

using platform::Code;
using platform::ExitStatus;
using platform::Handle;
using platform::Status;
using HeldId = std::uint64_t;
using Epoch = std::uint64_t;

extern const char* const held_env_name;  // "NEXUS_CORE_HELD"

enum class State {
    running = 1,  // live child owned by this core incarnation (or unpolled zombie; PID still ours)
    exited,       // reaped once (ExitStatus captured; core handles retained until retire)
    retired,      // core-held handles closed and finalized
    lost,         // persisted running row from an earlier core incarnation (stale PID never adopted)
};

const char* state_name(State state);

// One I/O stream attached to a held child. Core retains `held_handle` across swaps; `child_handle` is mapped to
// `target_fds` and closed in core immediately after spawn. If both are invalid, spawn calls local_pair().
struct ChannelSpec {
    std::vector<int> target_fds;
    std::string name;
    Handle held_handle;
    Handle child_handle;
};

struct SpawnRequest {
    std::string kind;
    std::vector<std::string> argv;
    bool inherit_environment = true;
    std::vector<std::string> environment;
    std::string directory;
    std::vector<ChannelSpec> channels;
};

struct ChannelInfo {
    std::vector<int> target_fds;
    std::string name;
};

// Persisted row in layer 3's (`core/record/`) `held_processes` table.
struct HeldRecord {
    HeldId id = 0;
    Epoch core_epoch = 0;
    std::string token;
    std::int64_t pid = 0;
    std::string kind;
    std::vector<std::string> argv;
    State state = State::running;
    bool has_exit_status = false;
    ExitStatus exit_status;
};

struct HeldInfo {
    HeldRecord record;
    Epoch lent_epoch = 0;  // 0 when unlent or reclaimed
    bool exit_delivered = false;
    std::vector<ChannelInfo> channels;
};

struct HeldSnapshot {
    HeldId next_id = 1;
    Epoch last_core_epoch = 0;
    std::vector<HeldRecord> records;
};

// Persistence adapter interface implemented by layer 3 (`core/record/`) over `held_processes`.
class HeldTable {
public: virtual ~HeldTable() = default;
    virtual Status load(HeldSnapshot& out) = 0;
    virtual Status save_meta(HeldId next_id, Epoch core_epoch) = 0;
    virtual Status upsert(const HeldRecord& record) = 0;
    virtual Status remove(HeldId id) = 0;
};

struct LendResult {
    HeldInfo info;
    std::size_t handles_sent = 0;
    bool exit_delivered = false;  // true iff child is exited and info.record carries ExitStatus
};

struct AdoptRequest {
    HeldId id = 0;
    std::string token;             // required identity token check
    std::int64_t expected_pid = 0; // optional additional match (> 0 to check)
};

enum class Step {
    open = 1, reconcile, app_begin, app_disconnect, spawn, poll_alive, poll_exited,
    lend, lend_refused, reclaim, stop, stop_refused, retire, adopt_ok, adopt_refused, install_allowed, install_refused,
};

class Observer {
public: virtual ~Observer() = default;
    virtual void seen(Step step, HeldId id, const HeldInfo* info) = 0;
};

class Manager {
public: Manager() = default;
    ~Manager();
    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;

    Status open(HeldTable* table = nullptr, Observer* observer = nullptr);
    Status shutdown();

    Epoch core_epoch() const { return core_epoch_; }
    Epoch app_epoch() const { return app_epoch_; }
    bool app_connected() const { return app_connected_; }

    Status begin_app(Epoch& out_app_epoch);
    Status disconnect_app();
    Status spawn(SpawnRequest& request, HeldInfo& out);
    Status poll(HeldId id, HeldInfo& out);
    Status poll_all();
    Status adopt(const AdoptRequest& request, HeldInfo& out);
    Status reclaim(HeldId id);
    Status lend(HeldId id, const Handle& connection, LendResult& out);
    Status stop(HeldId id, ExitStatus& out);
    Status retire(HeldId id);
    Status get(HeldId id, HeldInfo& out) const;
    std::vector<HeldInfo> list() const;

private: struct Channel { std::vector<int> target_fds; std::string name; Handle handle; };
    struct Entry {
        HeldRecord record;
        Epoch lent_epoch = 0;
        bool exit_delivered = false;
        bool from_prior_core = false;
        std::vector<Channel> channels;
        platform::Process process;
    };

    HeldTable* table_ = nullptr;
    Observer* observer_ = nullptr;
    Epoch core_epoch_ = 1;
    Epoch app_epoch_ = 0;
    bool app_connected_ = false;
    HeldId next_id_ = 1;
    std::uint64_t token_seq_ = 0;
    std::vector<Entry> entries_;
    std::deque<HeldRecord> retired_meta_;
    static constexpr std::size_t kMaxRetiredMeta = 64;

    Entry* find(HeldId id);
    const Entry* find(HeldId id) const;
    Status lookup(const char* op, HeldId id, Entry*& out);
    void notify(Step step, HeldId id, const Entry* e) const;
    Status persist(const Entry& e);
    Status poll_entry(Entry& e);
    static Status terminate_and_wait(Entry& e, ExitStatus* out_st);
    std::string next_token(HeldId id);
    static HeldInfo info_of(const Entry& e);
};

// Open Question 4 ("core install refuses from nexus's process tree"): origin check + guarded install wrapper.
Status check_install_origin(const std::string& marker, std::int64_t caller_pgid, const HeldSnapshot* snapshot = nullptr,
                            bool core_live = false, const std::vector<std::int64_t>& ancestors = {}, std::int64_t core_pid = 0);
Status check_live_install_origin(const std::string& root, HeldTable* table = nullptr, Observer* held_observer = nullptr);
Status install(const std::string& root, const std::string& executable, std::string& id,
               HeldTable* table = nullptr, boot::Observer* boot_observer = nullptr, Observer* held_observer = nullptr);

}  // namespace nexus::core::held
