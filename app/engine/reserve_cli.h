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
// grants `reserve.set` ONLY on POSIX when opening the parsed state directory with
// O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC and fstat()ing it confirms ownership by
// geteuid() and zero group/other mode bits ((st_mode & 0077) == 0). Fails closed on Windows.
class StateDirOwnerReserveCaps final : public jobs::CapabilityChecker {
public:
    explicit StateDirOwnerReserveCaps(std::string state_dir) : state_dir_(std::move(state_dir)) {}
    bool granted(const std::string& principal, const std::string& capability) const override;

private:
    std::string state_dir_;
};

int run_reserve_cli(const std::vector<std::string>& args, const std::string& state_dir,
                    jobs::Clock& clock, std::string& out_stdout, std::string& out_stderr,
                    jobs::CapabilityChecker* caps = nullptr, bool allow_state_dir_owner_caps = false);

}  // namespace nexus::app::engine
