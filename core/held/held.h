// nexus core, layer 5: held processes (docs/design/nexus-2.md, "Held processes"). Plain C++17 over layer 1 and
// layer 2; held to its rules by core/models/CoreHeld.tla, and bound to it by core/tests/held_walk.cpp.
#pragma once

#include <cstdint>
#include <functional>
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

enum class State { running = 1, exited, retired, lost };
const char* state_name(State state);
// Returns true iff a NUL-delimited process environment buffer contains exact "NEXUS_CORE_HELD=<token>".
bool env_buffer_has_held_token(const char* buf, std::size_t len, const std::string& token);

struct ChannelSpec { std::vector<int> target_fds; std::string name; Handle held_handle, child_handle; };
struct SpawnRequest {
    std::string kind, directory;
    std::vector<std::string> argv, environment;
    bool inherit_environment = true;
    std::vector<ChannelSpec> channels;
};
struct ChannelInfo { std::vector<int> target_fds; std::string name; };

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
    Epoch lent_epoch = 0;
    bool exit_delivered = false;
    std::vector<ChannelInfo> channels;
};

struct HeldSnapshot { HeldId next_id = 1; Epoch last_core_epoch = 0; std::vector<HeldRecord> records; };

class HeldTable {
public: virtual ~HeldTable() = default;
    virtual Status load(HeldSnapshot& out) = 0;
    virtual Status save_meta(HeldId next_id, Epoch core_epoch) = 0;
    virtual Status upsert(const HeldRecord& record) = 0;
    virtual Status remove(HeldId id) = 0;
};

struct LendResult { HeldInfo info; std::size_t handles_sent = 0; bool exit_delivered = false; };
struct AdoptRequest { HeldId id = 0; std::string token; std::int64_t expected_pid = 0; };

enum class Step {
    open = 1, reconcile, app_begin, app_disconnect, spawn, poll_alive, poll_exited,
    lend, lend_refused, reclaim, stop, stop_refused, retire, adopt_ok, adopt_refused, install_allowed, install_refused,
};

class Observer {
public: virtual ~Observer() = default;
    virtual void seen(Step step, HeldId id, const HeldInfo* info) = 0;
};

struct HeldTestAccess;

class Manager {
public: Manager() = default;
    ~Manager();
    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;

    Status open(HeldTable* table = nullptr, Observer* observer = nullptr);
    Status shutdown();
    void set_stop_timeouts_ms(int term_ms, int kill_ms) noexcept { term_timeout_ms_ = term_ms; kill_timeout_ms_ = kill_ms; }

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
    using HandleSender = std::function<Status(std::size_t slot, platform::native_handle h)>;
    using ExitNotifier = std::function<Status(const HeldInfo& info)>;
    Status lend(HeldId id, const Handle& connection, LendResult& out);
    Status lend_via(HeldId id, const HandleSender& send_one, LendResult& out, const ExitNotifier& notify_exit = {});
    Status mark_exit_delivered(HeldId id);
    Status stop(HeldId id, ExitStatus& out);
    Status retire(HeldId id);
    // Retires and removes all State::lost entries (explicit after open() so callers/tests can inspect reconciled
    // State::lost records before pruning; production core startup calls prune_lost() immediately after open()).
    Status prune_lost();
    Status get(HeldId id, HeldInfo& out) const;
    std::vector<HeldInfo> list() const;

private: friend struct HeldTestAccess;
    struct Channel { std::vector<int> target_fds; std::string name; Handle handle; };
    struct Entry {
        HeldRecord record;
        Epoch lent_epoch = 0;
        bool exit_delivered = false, from_prior_core = false, reaped_pending = false;
        ExitStatus pending_exit{};
        std::vector<Channel> channels;
        platform::Process process;
    };

    HeldTable* table_ = nullptr;
    Observer* observer_ = nullptr;
    Epoch core_epoch_ = 1, app_epoch_ = 0;
    bool app_connected_ = false, csprng_fail_test_ = false;
    HeldId next_id_ = 1, unreapable_id_test_ = 0;
    int term_timeout_ms_ = 50, kill_timeout_ms_ = 250, fail_lend_at_test_ = -1;
    std::vector<Entry> entries_;
    std::deque<HeldRecord> retired_meta_;
    static constexpr std::size_t kMaxRetiredMeta = 64;

    Entry* find(HeldId id);
    const Entry* find(HeldId id) const;
    Status lookup(const char* op, HeldId id, Entry*& out);
    void notify(Step step, HeldId id, const Entry* e) const;
    Status persist_record(const HeldRecord& r);
    Status poll_entry(Entry& e);
    Status terminate_and_wait(Entry& e, ExitStatus* out_st);
    Status next_token(std::string& out);
    static HeldInfo info_of(const Entry& e);
};

Status check_install_origin(const std::string& marker, std::int64_t caller_pgid,
                            const HeldSnapshot* snapshot = nullptr, bool core_live = false,
                            const std::vector<std::int64_t>& ancestors = {}, std::int64_t core_pid = 0,
                            bool ancestry_verified = true, std::int64_t caller_sid = 0, bool has_core_fd = false);
Status check_live_install_origin(const std::string& root, HeldTable* table = nullptr, Observer* held_observer = nullptr);
Status install(const std::string& root, const std::string& executable, std::string& id,
               HeldTable* table = nullptr, boot::Observer* boot_observer = nullptr, Observer* held_observer = nullptr);

}  // namespace nexus::core::held
