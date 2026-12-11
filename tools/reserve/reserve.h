// nexus-reserve, folded from the Go helper in this directory. mcp-call on a session path, and --watch.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::reserve {

inline constexpr int kNoSlotExit = 75;
inline constexpr std::int64_t kPollMs = 1000;

// This nexus server's pool, on every answer. nova-reserve in a shell is a different ledger.
inline constexpr char kPool[] =
    "this nexus server's reservations, for nexus_reserve calls only; nova-reserve in a shell keeps the "
    "machine's separate pool (/var/tmp/nova-reserve) and the two do not exclude each other";

struct Lease {
    bool job = false;
    std::string token;
    std::int64_t until = 0;
    bool exclusive = false;
    int slots = 0;

    // Slots held on a host of this capacity. 0 slots (a ledger from before slots were a count) is one.
    int taken(int capacity) const;
};

struct Request {
    std::vector<std::string> argv;
    std::optional<int> wait_seconds;
    std::optional<int> seconds;
    bool job = false;
    std::optional<int> slots;
    std::string action;
    std::optional<int> minutes;
    std::string lease;
    std::optional<bool> exclusive;
};

struct Held {
    std::string lease;
    std::int64_t until = 0;
    bool exclusive = false;
    int slots = 0;
    bool job = false;
};

struct Reply {
    std::string state = "status";
    std::string pool = kPool;
    int capacity = 0;
    int available = 0;
    std::optional<Held> held;
};

struct CallStatus {
    std::string error;
    bool no_slot = false;
    bool ok() const { return error.empty(); }
};

struct Outcome {
    Reply reply;
    bool changed = false;
    CallStatus status;
};

struct CallOptions {
    std::function<std::int64_t()> now;
    std::function<bool(unsigned char*, std::size_t)> random;
};

std::string no_slot_message(int want, int capacity, int free_slots, int waited);

// Pure ledger step. now is unix seconds. random fills 16 bytes when a lease is minted. Expired rows are dropped
// only after the request is valid. changed is false on status, on a repeated acquire, and on every error.
Outcome transition(const Request& req, const std::string& owner, std::map<std::string, Lease>& leases, int capacity,
                   std::int64_t now, const std::function<bool(unsigned char*, std::size_t)>& random);

// One helper call. extra is the process args after the session path (principal, and project for run or sandbox).
// On success out is one JSON object and a newline, and reply is set when non-null.
CallStatus call(std::string_view context, std::string_view raw, std::string& out, Reply* reply,
                const std::vector<std::string>& extra, const CallOptions* opt);

int mcp_main(int argc, char** argv, std::string_view stdin_data, std::string& stdout_text, std::string& stderr_text);

struct Guard {
    std::function<bool()> parent_gone;
    std::function<bool()> group_gone;
    std::function<void()> kill_group;
    std::function<void(std::int64_t)> sleep_ms;
    std::function<void()> cleanup;
};

// True when the parent was gone and the group was killed.
bool watch(const Guard& guard);

// 0: not --watch. 1: ppid and pgid are set. 2: --watch with unusable arguments (err set, including newline).
int watch_invocation(int argc, char** argv, int& ppid, int& pgid, std::string& err);
int watch_invocation(int argc, char** argv, int& ppid, int& pgid, std::string& scratch, std::string& err);

bool granted(const std::string& dir, const std::string& principal, const std::string& capability);
std::string refusal(const std::string& dir, const std::string& principal, const std::string& capability);

}  // namespace nexus::reserve
