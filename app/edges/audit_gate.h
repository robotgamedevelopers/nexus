// nexus engine, layer A12: how an edge acts on its audit record's result. An audited action fails closed: an action
// whose record cannot be written does not happen (app/edges/models/AppEdges.tla, GuardedActionsAudited).
//  - A refusal stands whatever its record did; when the record was not written, the refusal's text says so.
//  - An irreversible action (a git clone, fetch or push; a forge write; a bench job) writes an "intent" record first,
//    and does not act when that record is not written.
//  - When the outcome record of an action that happened is not written, the action's caller gets an error naming the
//    cause; the intent record already stands for the action.
#pragma once

#include <string>

#include "jobs/jobs.h"

namespace nexus::app::edges::audit_gate {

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

// The answer when an action happened and its outcome record was not written.
inline Status done_unrecorded(const std::string& op, const Status& audit) {
    return Status{audit.ok() ? Code::os : audit.code, audit.os_error,
                  op + ": done, but its outcome audit record was not written (" + audit.what +
                      "); the intent record stands for it"};
}

}  // namespace nexus::app::edges::audit_gate
