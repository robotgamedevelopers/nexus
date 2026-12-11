#pragma once

#include <string>
#include <vector>

#include "app/jobs/jobs.h"

namespace nexus::app::engine {

// Folded single-binary `nexus-engine reserve` verb (t-n2-fold-reserve).
// Persists pool capacity and leases in the A2 Store at `<state_dir>/store` via A2ReserveStore
// and records audit entries in `<state_dir>/reserve-audit.jsonl`.
// Returns 0 on success, jobs::kReserveNoSlotExit (75) when busy, 2 on usage error, 1 on IO/store error.
int run_reserve_cli(const std::vector<std::string>& args, const std::string& state_dir,
                    jobs::Clock& clock, std::string& out_stdout, std::string& out_stderr,
                    jobs::CapabilityChecker* caps = nullptr);

}  // namespace nexus::app::engine
