---------------------------- MODULE SprintHook ----------------------------
(* nexus_sprint never acts as an AI without the AI asking (tools/sprint/main.go call; the AIs living in Nexus,
   2026-12-01). One AI, its sprint row as nova-sprint keeps it, and the AI's bus hook, which the Nexus server keeps and
   may start again (a restart, a handover).

   nova-sprint binds the sprint hook to the bus hook it was made on (modules/verbs/hooked.go): a row is hooked while its
   role is set and its session is the bus hook's id now. A verb that acts as the AI refuses with "hook in first" when
   the row is not hooked; a coordinator's verb also needs the coordinator's role. A read (show, queue, check, next)
   needs no hook and changes nothing. hook sets the role and binds the session, refused in another role while one is
   set (unhook first) and when already hooked as asked; unhook clears the row. The helper runs exactly the verb the AI
   asked for.

   Fault (the reversed witness, witnesses/WSprintHookAuto.cfg): "autohook" is the helper before 2026-12-01: on "hook in
   first" it ran `nova-sprint hook` in the role nova-sprint named (the row's, or the verb's when the row had none),
   unless that was a worker's hook for a coordinator's verb, and ran the verb once more. It took the coordinator's seat
   back mid-handover after the AI had unhooked. OnlyTheAIHooks must fail.

   The AI's own hook is kept across a new bus hook (tools/sprint/rehook.go; Emma and Stella, 2026-12-01: the 0.2.17
   install restarted the server and each had to hook in again by hand). When the server's new bus hook claims the AI's
   name (nova-bus's HOOK OK, src/server/bus_listener.h setClaimed) the server runs the rehook: a row the AI hooked and
   has not unhooked since, bound to an earlier bus hook, is bound to this one, in the role it holds. Nothing else: a
   row the AI unhooked, or never hooked, stays as it is. HookSurvivesRestart says it.

   Fault (the reversed witness, witnesses/WSprintHookNoRehook.cfg): "norehook" is the server before 2026-12-01, which
   ran nothing at the claim: the AI's hook was lost with every new bus hook. HookSurvivesRestart must fail. *)
EXTENDS Naturals

CONSTANTS MaxRestarts, \* how many times the server starts the AI's bus hook again
          Fault        \* "none", "autohook" or "norehook"

Roles == {"worker", "coordinator"}
None == "none"
\* The AI's calls: a read, a worker's verb (take: who: worker or coordinator), a coordinator's verb (hold, judge), its
\* own hook in a role and its own unhook; and the server starting the bus hook again.
\* ... and the server's rehook when the new bus hook claims the AI's name.
Ops == {"read", "act-worker", "act-coordinator", "hook", "unhook", "restart", "rehook"}
Outs == {"ok", "refused"}

VARIABLES bus,     \* the id of the AI's bus hook now
          row,     \* the AI's sprint row: [role: Roles \cup {None}, session: 0..MaxRestarts]
          last,    \* the step just taken: [op: Ops, asked: Roles \cup {None}, out: Outs]; a history variable
          claiming \* the bus hook was started again and has not yet claimed the name (no HOOK OK yet)

vars == <<bus, row, last, claiming>>

Hooked(r) == r.role # None /\ r.session = bus
Unhooked == [role |-> None, session |-> 0]

TypeOK ==
    /\ bus \in 0..MaxRestarts
    /\ row \in [role: Roles \cup {None}, session: 0..MaxRestarts]
    /\ last \in [op: Ops, asked: Roles \cup {None}, out: Outs]
    /\ claiming \in BOOLEAN

Init ==
    /\ bus = 0
    /\ row = Unhooked
    /\ last = [op |-> "read", asked |-> None, out |-> "ok"]
    /\ claiming = FALSE

Done(op, asked, out) == last' = [op |-> op, asked |-> asked, out |-> out]

\* The server starts the AI's bus hook again: the sprint hook it was bound to is no longer current.
Restart ==
    /\ bus < MaxRestarts
    /\ bus' = bus + 1
    /\ claiming' = TRUE
    /\ UNCHANGED row
    /\ Done("restart", None, "ok")

\* The new bus hook claims the name (HOOK OK), and the server runs the rehook (tools/sprint/rehook.go): a row with a
\* role, bound to an earlier bus hook, is hooked again in that role. With "norehook", nothing is run.
Rehook ==
    /\ claiming
    /\ claiming' = FALSE
    /\ UNCHANGED bus
    /\ IF Fault # "norehook" /\ row.role # None /\ row.session # bus
          THEN row' = [role |-> row.role, session |-> bus]
          ELSE UNCHANGED row
    /\ Done("rehook", None, "ok")

\* A read needs no hook and changes nothing.
Read == UNCHANGED <<bus, row>> /\ Done("read", None, "ok")

\* nova-sprint's own answer to an acting verb on row r: it runs when r is hooked in a role the verb takes.
Runs(r, need) == Hooked(r) /\ (need = "worker" \/ r.role = "coordinator")

\* The role "hook in first" names: the row's, else the verb's.
Named(need) == IF row.role # None THEN row.role ELSE need

\* An acting verb, as the helper runs it. With no fault, the one verb: run or refused, the row unchanged. With
\* "autohook", a refusal for the hook ran the named hook (but a worker's for a coordinator's verb) and the verb again.
Act(need) ==
    LET op == IF need = "worker" THEN "act-worker" ELSE "act-coordinator" IN
    /\ UNCHANGED bus
    /\ IF Runs(row, need) \/ Hooked(row)
          THEN UNCHANGED row /\ Done(op, None, IF Runs(row, need) THEN "ok" ELSE "refused")
       ELSE IF Fault = "autohook" /\ ~(Named(need) = "worker" /\ need = "coordinator")
          THEN LET hooked == [role |-> Named(need), session |-> bus] IN
               /\ row' = hooked
               /\ Done(op, None, IF Runs(hooked, need) THEN "ok" ELSE "refused")
       ELSE UNCHANGED row /\ Done(op, None, "refused")

\* The AI's own hook in role r: refused in another role while one is set, and when already hooked as asked.
Hook(r) ==
    /\ UNCHANGED bus
    /\ IF (row.role # None /\ row.role # r) \/ (row.role = r /\ Hooked(row))
          THEN UNCHANGED row /\ Done("hook", r, "refused")
          ELSE row' = [role |-> r, session |-> bus] /\ Done("hook", r, "ok")

\* The AI's own unhook: clears the row; refused when there is nothing to unhook.
Unhook ==
    /\ UNCHANGED bus
    /\ IF row.role = None
          THEN UNCHANGED row /\ Done("unhook", None, "refused")
          ELSE row' = Unhooked /\ Done("unhook", None, "ok")

Next ==
    \/ Restart
    \/ Rehook
    \/ /\ UNCHANGED claiming
       /\ \/ Read
          \/ \E need \in Roles : Act(need)
          \/ \E r \in Roles : Hook(r)
          \/ Unhook

Spec == Init /\ [][Next]_vars

\* The row changes only by the AI's own hook or unhook, and by the rehook binding a hook the AI made to the bus hook
\* now, in the role it holds: Nexus hooks no one in, takes no seat and picks no role.
OnlyTheAIHooks ==
    [][row' # row => \/ last'.op \in {"hook", "unhook"}
                     \/ last'.op = "rehook" /\ row'.role = row.role /\ row.role # None]_vars

\* The AI's hook outlives its bus hook: once the new bus hook has claimed the name, a row the AI hooked and has not
\* unhooked since is hooked (Emma and Stella, 2026-12-01).
HookSurvivesRestart == ~claiming /\ row.role # None => Hooked(row)

\* A role is only ever the one the AI asked for, in the step it asked.
RoleAsked == [][row'.role # row.role /\ row'.role # None => last'.op = "hook" /\ last'.asked = row'.role]_vars

\* An unhook stays until the AI's own hook.
UnhookStays == [][row.role = None /\ row'.role # None => last'.op = "hook"]_vars

\* A read is never refused and never changes the row.
ReadsChangeNothing == [][last'.op = "read" => row' = row /\ last'.out = "ok"]_vars
=============================================================================
