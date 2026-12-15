// nexus_reserve, the MCP tool, over the A6 ReservePool and the A6 walled JobManager: v1's tool (tools/reserve,
// nexus-reserve mcp-call; drivers/rpc/nexus_rpc/tools.json) with its schema, answers, errors and exits, ported into
// the engine's own pool rather than a helper's ledger directory.
//
// Actions: status, acquire, renew, release, set (reserve.set grant), run (the bound project's argv on a reserved
// slot, waiting up to waitSeconds), sandbox (the same, unreserved). run and sandbox block the calling thread until
// the command ends (at most `seconds`), so the engine calls this off its event loop, as v1 did in a helper process.
//
// Shape kept for nova-sprint v3 (docs/SPEC-V3.md, the planned resource arbiter): the caller's identity comes from
// the transport (ReserveCaller), never from the arguments; a lease is an opaque handle passed back as "lease"; the
// slot count is one resource among the many v3 will name; and no-slot stays a distinct, retryable outcome.
#pragma once

#include "jobs/jobs.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::jobs {

inline constexpr char kReserveToolName[] = "nexus_reserve";
extern const char* const kReserveToolDescription;
// The inputSchema, word for word v1's (drivers/rpc/nexus_rpc/tools.json).
extern const char* const kReserveToolInputSchema;
// How long the transport waits for the call: run and sandbox their 7200 s limit, 3600 s wait and a margin.
inline constexpr int kReserveToolTimeoutRunSeconds = 10815;
inline constexpr int kReserveToolTimeoutOtherSeconds = 15;

inline constexpr std::size_t kReserveRequestMaxBytes = 65536;
inline constexpr std::size_t kReserveJobOutputCap = 262144;
inline constexpr int kReserveJobDefaultSeconds = 60;
inline constexpr int kReserveJobMaxSeconds = 7200;
inline constexpr int kReserveJobMaxWaitSeconds = 3600;
inline constexpr std::size_t kReserveJobMaxArgv = 256;

// Who calls, bound by the transport. owner is the session the lease belongs to; principal the AI (its grants and
// its wall profile); project the session's bound project directory (run and sandbox only); state_dir the server's
// state, which a project may neither be nor contain, nor sit inside outside the caller's own work dir.
struct ReserveCaller {
    std::string owner;
    std::string principal;
    std::string project;
    std::string state_dir;
    // v2 keeps each AI's work dir inside the state (<state_dir>/work/<ai>, BrokerDirectory::ai_work_root_base): a
    // project inside the state is allowed only inside work_root/<principal>.
    std::string work_root;
};

// The tool's answer as v1's helper gave it: exit 0 with one JSON line, 1 with an error line, 75 (kReserveNoSlotExit)
// with the no-slot line. is_error is what the MCP result says.
struct ReserveToolAnswer {
    int exit = 0;
    bool is_error = false;
    std::string text;
};

// The seam run and sandbox start their command through. The engine's is JobManagerReserveHost.
class ReserveJobHost {
public:
    struct Progress {
        bool ended = false;
        int exit = -1;  // the command's exit; -1 when a signal ended it (v1: ProcessState.ExitCode())
        std::string output;
        bool truncated = false;
    };
    virtual ~ReserveJobHost() = default;
    virtual Status start(const JobSpec& spec, std::uint64_t& id) = 0;
    virtual Status poll(std::uint64_t id, Progress& out) = 0;
    virtual Status cancel(std::uint64_t id) = 0;
};

// Over the A6 JobManager: walled held processes, drained and capped. Not thread-safe; the engine serialises it.
class JobManagerReserveHost final : public ReserveJobHost {
public:
    explicit JobManagerReserveHost(JobManager& jobs) : jobs_(jobs) {}
    Status start(const JobSpec& spec, std::uint64_t& id) override;
    Status poll(std::uint64_t id, Progress& out) override;
    Status cancel(std::uint64_t id) override;

private:
    JobManager& jobs_;
};

// v1's operator grants file (tools/capabilities Granted): <dir>/tool-grants, "<ai> <capability>" lines, read at
// each check so a revocation holds at once; a file that is not this login's own, owner-only, singly linked regular
// file, or any malformed line, grants nothing.
class ToolGrantsFile final : public CapabilityChecker {
public:
    explicit ToolGrantsFile(std::string dir) : dir_(std::move(dir)) {}
    bool granted(const std::string& principal, const std::string& capability) const override;
    std::string grant_how(const std::string& principal, const std::string& capability) const override;
    std::string path() const { return dir_ + "/tool-grants"; }

private:
    std::string dir_;
};

struct ReserveToolEnv {
    ReservePool* pool = nullptr;
    ReserveJobHost* jobs = nullptr;              // run and sandbox are refused without one
    std::function<std::int64_t()> now_ms;        // monotonic milliseconds; steady_clock when empty
    std::function<void(int ms)> sleep_ms;        // the thread sleeps; std::this_thread when empty
    std::function<bool()> stop_requested;        // the caller went away (v1: SIGTERM or the parent gone)
};

ReserveToolAnswer reserve_tool_call(ReserveToolEnv& env, const ReserveCaller& caller, std::string_view arguments_json);

// v1's no-slot line (tools/reserve main.go noSlot).
std::string reserve_no_slot_message(int want, int capacity, int free_slots, int waited_seconds);

// The pool's answer as v1 encoded it (one JSON object, no newline): state, pool, capacity, available, your_lease.
std::string reserve_reply_json(const ReserveReply& reply);

}  // namespace nexus::app::jobs
