// nexus engine, layer A12: how an edge acts on its audit record's result. An audited action fails closed: an action
// whose record cannot be written does not happen (app/edges/models/AppEdges.tla, GuardedActionsAudited).
//  - A refusal stands whatever its record did; when the record was not written, the refusal's text says so.
//  - An irreversible action (a git clone, fetch or push; a forge write; a bench job) writes an "intent" record first,
//    and does not act when that record is not written.
//  - When the outcome record of an action that happened is not written, the action's caller gets an error naming the
//    cause; the intent record already stands for the action.
#pragma once

#include "jobs/audit_gate.h"

namespace nexus::app::edges {
// One set of rules for every audited action: the jobs layer's (app/jobs/audit_gate.h).
namespace audit_gate = jobs::audit_gate;
}  // namespace nexus::app::edges
