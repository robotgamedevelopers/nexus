#pragma once

#include <string>
#include <vector>

#include "app/jobs/jobs.h"

namespace nexus::app::engine {

// C++ reserve CLI layer for `nexus-engine reserve` (t-n2-fold-reserve).
// Provides the core pool verbs (`status`, `acquire`, `renew`, `release`, `set`) over the A2 Store
// at `<state_dir>/store` via A2ReserveStore and records redacted audit entries in
// `<state_dir>/reserve-audit.jsonl` (legacy Go `tools/reserve` stays until `run`/`sandbox` verbs land).
// `status` without `--owner` reports capacity/counts only; `status --owner <name>` reports only that
// caller's own lease summary and never prints raw lease tokens or other owners' leases.
// Returns 0 on success, jobs::kReserveNoSlotExit (75) when busy, 2 on usage error, 1 on IO/store error.
// OS-enforced operator capability checker for `reserve set`:
// grants `reserve.set` ONLY when the reserve state directory is owned by the effective uid and
// has no group/other permission bits (0700 on POSIX; creating it 0700 if missing).
class StateDirOwnerReserveCaps final : public jobs::CapabilityChecker {
public:
    explicit StateDirOwnerReserveCaps(std::string state_dir) : state_dir_(std::move(state_dir)) {}
    bool granted(const std::string& principal, const std::string& capability) const override;

private:
    std::string state_dir_;
};

int run_reserve_cli(const std::vector<std::string>& args, const std::string& state_dir,
                    jobs::Clock& clock, std::string& out_stdout, std::string& out_stderr,
                    jobs::CapabilityChecker* caps = nullptr);

}  // namespace nexus::app::engine
