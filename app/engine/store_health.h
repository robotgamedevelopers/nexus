// Row 3.8 (t-sp-after-commit), part 2, area store-uncertain (ENG-4, BUS-9, JOBS-24): the engine's A2 store state as
// codes callers can see, and a store commit result as the bus sees it. Codes only: every word the person reads about
// them belongs to Starlark (rule 9).
#pragma once

#include "app/bus/traits.h"
#include "app/bus/types.h"
#include "app/store/status.h"
#include "app/store/store.h"

#include <string>

namespace nexus::app::engine {

// "ok": writes may commit. "store_failed": a write or sync failed and the store refuses every write until the server
// restarts and reopens it; memory holds what the disk holds. "store_uncertain": as store_failed, and the commit that
// failed may be durable, so memory may lack it until the reopen. Either way the engine fails stop (v1's rule): it does
// not reopen the store in place, since the store is shared by reference with the bus backend, the drivers, sync, the
// cursor, the board and the jobs adapters, several of which keep their own copies loaded at open, so only a restart
// reloads them all together.
inline const char* store_health(const store::Store& s) {
    if (s.outcome_uncertain()) return bus::kStoreUncertain;
    if (s.failed()) return bus::kStoreFailed;
    return "ok";
}

// Only the store's own Conflict is a CAS conflict; an uncertain commit is never a plain refusal.
inline bus::Status bus_status_from_store(const store::Status& st) {
    switch (st.code()) {
    case store::Status::Code::Ok:
        return bus::Status::Ok();
    case store::Status::Code::Conflict:
        return bus::Status::Refused("cas_conflict", st.message(), "reload and retry");
    case store::Status::Code::Uncertain:
        return bus::Status::Refused(bus::kStoreUncertain, st.message());
    case store::Status::Code::Failed:
        return bus::Status::Refused(bus::kStoreFailed, st.message());
    case store::Status::Code::Refused:
    case store::Status::Code::NotFound:
    case store::Status::Code::Busy:
        break;
    }
    return bus::Status::Refused("store_io", st.message(), "verify A2 store disk health");
}

// The answer a direct caller of the engine's RPC gets once the store has failed (the op is not run, or its own
// answer is dropped): a code, never the failed write's Refused or Failed. The L6 and SSP hosts send nothing at all and
// exit instead (UnifiedServerEngine::fail_stop).
inline std::string fail_stop_reply(const char* health) {
    return std::string("{\"ok\":false,\"error\":\"") + health + "\",\"store_health\":\"" + health + "\"}";
}

}  // namespace nexus::app::engine
