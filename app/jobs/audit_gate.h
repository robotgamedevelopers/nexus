// nexus engine, layer A6: how an audited action acts on its audit record's result. An audited action fails closed:
// an action whose record cannot be written does not happen, or is rolled back (app/jobs/models/AppJobs.tla,
// GuardedActionsAudited; app/edges/models/AppEdges.tla).
//  - A refusal stands whatever its record did; when the record was not written, the refusal's text says so.
//  - An irreversible action writes an "intent" record first and does not act when that record is not written.
//  - A reversible action recorded after it is done is undone when its record is not written. An ended-work
//    confirmation undone this way leaves the notice owed, so it is given again: a repeat, never a loss.
//  - A stopping action (cancel, release, removing what nexus itself made) and an observation (a job's exit) are never
//    held back by the audit log: holding back a stop would turn a log outage into a runaway. Its caller gets an error
//    naming the cause.
//  - An action that happened and whose outcome record was not written (done_unrecorded) keeps its outcome: a caller
//    that ran a job reads the job's exit and output as they are, and passes the audit failure on beside them
//    (is_done_unrecorded), never in their place. Whether an action landed is decided from the action itself (a job's
//    exit code, never this answer); the answers below are told apart by a flag in os_error, never by their text,
//    which an outside program's output could contain.
// Errors carry the audit log's cause without its file path: they are read by AIs (audit_cause).
#pragma once

#include <string>

#include "jobs/jobs.h"

namespace nexus::app::jobs::audit_gate {

using core::platform::Code;
using core::platform::Status;

inline constexpr const char* kDoneUnrecorded = ": done, but its outcome audit record was not written (";

// The flags in os_error (negative: never an errno or an exit code, which are not below zero).
inline constexpr int kAuditNotDone = -1001;         // not_done, rolled_back: the action did not happen (or was undone)
inline constexpr int kAuditDoneUnrecorded = -1002;  // done_unrecorded: the action happened, its record failed

// The audit log's answer, without the server path FileAuditSink names in it.
inline std::string audit_cause(const Status& audit) {
    static constexpr const char* kPathed[] = {"audit: cannot open ", "audit: write failed on "};
    for (const char* prefix : kPathed) {
        const std::string p(prefix);
        if (audit.what.compare(0, p.size(), p) == 0) return p.substr(0, p.size() - 1) + " the audit log";
    }
    return audit.what;
}

// The refusal, unchanged when its audit record was written; otherwise with "; audit not written: <cause>" appended.
inline Status refused(Status refusal, const Status& audit) {
    if (!audit.ok()) refusal.what += "; audit not written: " + audit_cause(audit);
    return refusal;
}

// The answer when an intent record was not written: the action was not done.
inline Status not_done(const std::string& op, const Status& audit) {
    return Status{audit.ok() ? Code::os : audit.code, kAuditNotDone,
                  op + ": audit not written (" + audit_cause(audit) + "); not done"};
}

// The answer when a reversible action's record was not written and the action was undone.
inline Status rolled_back(const std::string& op, const Status& audit) {
    return Status{audit.ok() ? Code::os : audit.code, kAuditNotDone,
                  op + ": audit not written (" + audit_cause(audit) + "); rolled back"};
}

// The answer when a reversible action's record was not written and undoing it failed too: the action may stand.
inline Status rollback_failed(const std::string& op, const Status& audit, const Status& undo) {
    return Status{undo.ok() ? Code::os : undo.code, undo.os_error,
                  op + ": audit not written (" + audit_cause(audit) + "); rollback failed (" + undo.what +
                      "): the action may stand unrecorded"};
}

// A rolled_back answer, or rollback_failed when the first failed undo step in `undo` is not ok.
inline Status undone(const std::string& op, const Status& audit, const Status& undo) {
    return undo.ok() ? rolled_back(op, audit) : rollback_failed(op, audit, undo);
}

// The answer when an action happened and its outcome record was not written.
inline Status done_unrecorded(const std::string& op, const Status& audit) {
    return Status{audit.ok() ? Code::os : audit.code, kAuditDoneUnrecorded,
                  op + kDoneUnrecorded + audit_cause(audit) + ")"};
}

// True when `s` says an action happened and only its record failed: its outcome stands.
inline bool is_done_unrecorded(const Status& s) { return !s.ok() && s.os_error == kAuditDoneUnrecorded; }

// True when `s` failed because an audit record was not written (an intent not written, or an outcome).
inline bool is_audit_failure(const Status& s) {
    return !s.ok() && (s.os_error == kAuditNotDone || s.os_error == kAuditDoneUnrecorded);
}

// The first of `a`, `b` that is not ok (a stands before b); a failure that is more than a missing outcome record (a
// refused commit, say) stands before one that is only that, so no caller goes on past it.
inline Status first_failure(const Status& a, const Status& b) {
    if (a.ok()) return b;
    return is_done_unrecorded(a) && !b.ok() && !is_done_unrecorded(b) ? b : a;
}

}  // namespace nexus::app::jobs::audit_gate
