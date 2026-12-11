// nexus engine, layer A6: how an audited action acts on its audit record's result. An audited action fails closed:
// an action whose record cannot be written does not happen, or is rolled back (app/jobs/models/AppJobs.tla,
// GuardedActionsAudited; app/edges/models/AppEdges.tla).
//  - A refusal stands whatever its record did; when the record was not written, the refusal's text says so.
//  - An irreversible action writes an "intent" record first and does not act when that record is not written.
//  - A reversible action recorded after it is done is undone when its record is not written.
//  - A stopping action (cancel, release) and an observation (a job's exit) are never held back by the audit log:
//    holding back a stop would turn a log outage into a runaway. Its caller gets an error naming the cause.
#pragma once

#include <string>

#include "jobs/jobs.h"

namespace nexus::app::jobs::audit_gate {

using core::platform::Code;
using core::platform::Status;

// The refusal, unchanged when its audit record was written; otherwise with "; audit not written: <cause>" appended.
inline Status refused(Status refusal, const Status& audit) {
    if (!audit.ok()) refusal.what += "; audit not written: " + audit.what;
    return refusal;
}

// The answer when an intent record was not written: the action was not done.
inline Status not_done(const std::string& op, const Status& audit) {
    return Status{audit.ok() ? Code::os : audit.code, audit.os_error,
                  op + ": audit not written (" + audit.what + "); not done"};
}

// The answer when a reversible action's record was not written and the action was undone.
inline Status rolled_back(const std::string& op, const Status& audit) {
    return Status{audit.ok() ? Code::os : audit.code, audit.os_error,
                  op + ": audit not written (" + audit.what + "); rolled back"};
}

// The answer when an action happened and its outcome record was not written.
inline Status done_unrecorded(const std::string& op, const Status& audit) {
    return Status{audit.ok() ? Code::os : audit.code, audit.os_error,
                  op + ": done, but its outcome audit record was not written (" + audit.what + ")"};
}

}  // namespace nexus::app::jobs::audit_gate
