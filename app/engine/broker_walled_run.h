// nexus_ssh and nexus_github through the walled runner (row 1.12, t-sp-ssh-github).
//
// The broker plans a call (app/broker/ssh_github.h plan_ssh / plan_github: arguments, policy, the program, its argv and
// its environment, with no secret in any of them) and finishes it (finish_ssh / finish_github) when it has run. This
// file is the step between: it turns a plan into a WalledRunRequest for the calling seat, looks up the plan's secrets
// (the GitHub token) and hands them to the runner as vault::SecretBytes, which the runner puts in the program's
// environment after its plan, wipes from this process once the program is spawned, and redacts from what it prints.
// Nothing here runs, waits or sleeps: the runner runs the program off the loop and calls back on it.
//
// The run is the broker's own (WalledRunMode::BrokerOwned): v1 runs gh and ssh outside the AI's sandbox, as the
// server login. It gets none of the seat's roots; its wall grants a scratch directory and the plan's broker grant.
// A copy is staged in that scratch directory by the runner's worker (stage_copy_into, commit_copy_from), off the loop.
// Identity is the connection's: the request names the caller the transport bound and the connection's tag; the
// runner resolves the seat from the server's own records, and refuses a caller it does not know.
#pragma once

#include "app/broker/ssh_fleet.h"
#include "app/broker/ssh_github.h"
#include "app/engine/async_jobs.h"
#include "app/engine/live_calls.h"
#include "app/engine/walled_runner.h"
#include "nexus/vault/types.h"

#include <functional>
#include <memory>
#include <set>
#include <mutex>
#include <string>
#include <string_view>

namespace nexus::app::engine {

// Looks a secret up by its vault name. False: `why` says why there is none; `out` is left empty.
using BrokerSecretLookup = std::function<bool(std::string_view vault_name, vault::SecretBytes& out, std::string& why)>;

// The runner's request for `plan`, run for `caller` on `conn`, without its secrets.
[[nodiscard]] WalledRunRequest broker_run_request(const broker::CallerContext& caller, AsyncConnectionTag conn,
                                                  const broker::BrokerRunPlan& plan);

// What a finished run gives the broker's finish step: the runner's words for a run that never started, was cancelled
// or stopped; timed_out for its deadline; 128 + the signal for a program a signal ended. A cancelled one is a call that was
// ended (call_ended): nothing else cancels a broker's run.
[[nodiscard]] broker::CommandOutput broker_output_from(const WalledRunResult& r);

// Looks up the plan's secrets and submits the run. True: `done` is called once with the outcome, on the loop thread.
// False: nothing was submitted, `done` is never called, and `why` says why (a missing secret, or the runner's refusal).
// `live`: a nexus_ssh or nexus_github run stands there while it lasts, for the person's message to end; when one waits
// already nothing is run, and `done` is called at once. nexus_secrets exec does not, as in v1.
bool submit_broker_run(WalledProcessRunner& runner, AsyncConnectionTag conn, const broker::CallerContext& caller,
                       const broker::BrokerRunPlan& plan, const BrokerSecretLookup& secrets,
                       broker::BrokerRunDone done, std::string& why, LiveCalls* live = nullptr);

// nexus_ssh's fleet read (row 1.12 part 4), the step before its plan: one job on the coordinator whose worker runs
// broker::read_fleet_for (the registry through `registry_runner`, the this-machine probe, the known_hosts copy and,
// while `key_types` is empty, `ssh -Q key`, whose answer it keeps there for later calls). The registry read is the
// server's own fixed `nova-config machine list --json` (fleet_registry_read_spec: nothing of the call's arguments is
// in it), as v1's fleet_rows runs it outside any AI's sandbox. `done` is called once on the loop thread with the
// snapshot; a read the coordinator ended (its deadline, a stop, a cancel) answers a snapshot that is not ok, with
// the coordinator's words. False: nothing was submitted, `done` is never called, and `why` says why. `live`: as for
// submit_broker_run, since the call waits here first.
struct BrokerFleetRead {
    std::shared_ptr<broker::ProcessRunner> registry_runner;
    broker::HereProbe probe;
    std::shared_ptr<std::set<std::string>> key_types;
    std::shared_ptr<std::mutex> key_types_mu;
    std::function<std::uint64_t()> now_ms;
    // The registry's password, given to its program by a file in `private_dir` (the server's own) for that run alone.
    std::shared_ptr<vault::SecretBytes> password;
    std::string private_dir;
};
// `spec` (nova-config) run once, the registry's password in a file of `private_dir` for that run, as submit_fleet_read
// gives it. No password: as it is. Off the loop.
broker::CommandOutput run_registry_read(broker::ProcessRunner& runner, broker::CommandSpec spec, int seconds,
                                        const vault::SecretBytes* password, const std::string& private_dir);
bool submit_fleet_read(AsyncJobCoordinator& jobs, AsyncConnectionTag conn, const broker::CallerContext& caller,
                       const std::string& host, const broker::BrokerDirectory& dir,
                       const std::vector<std::string>& inherited_env, const BrokerFleetRead& with,
                       std::function<void(broker::FleetSnapshot)> done, std::string& why, LiveCalls* live = nullptr);

}  // namespace nexus::app::engine
