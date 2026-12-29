----------------------- MODULE AppDeferredPersonTrace -----------------------
EXTENDS Naturals, Sequences, AppDeferredPersonTraceData
VARIABLES phase, disk, shown, owner, down, i
M == INSTANCE AppDeferredPerson WITH Fault <- "none"

\* A ready driver starts directly at the model's intent boundary. The other
\* two walks first persist the original body while Muse selects its model.
Path == CASE Scenario = 1 -> <<"intent", "cold", "cold">>
          [] Scenario = 2 -> <<"hold", "cold", "cold">>
          [] Scenario = 3 -> <<"hold", "intent", "write", "cold", "cold">>
          [] Scenario = 4 -> <<"hold", "cold", "cold">>

\* Scenario 4 is the ACP wait: the prompt is held for the setting's answer
\* while Grok answers nothing, then the server loses power twice.
Init ==
    /\ i = 1
    /\ down = FALSE
    /\ owner = IF Scenario = 4 THEN "acp" ELSE "muse"
    /\ IF Scenario = 1
       THEN /\ phase = "intent" /\ disk = M!Empty /\ shown = 1
       ELSE M!Init

Next ==
    IF i = Len(Path) THEN UNCHANGED <<i, phase, disk, shown, owner, down>>
    ELSE /\ i' = i + 1
         /\ CASE Path[i+1] = "intent" -> M!Intent
              [] Path[i+1] = "write" -> M!Write /\ phase' = "sent"
              [] Path[i+1] = "cold" -> M!ColdOpen

\* The model tracks only person entries. Recovery adds a continuation at
\* the front iff a write could have reached the host, even with zero bytes.
Wake == [text |-> "wake", shown |-> FALSE]
DeferredMatches ==
    /\ Len(Trace) = Len(Path)
    /\ LET r == Trace[i]
           cold == Path[i] = "cold"
           uncertain == cold /\ phase \in {"sent", "uncertain"}
       IN /\ r.op = Path[i]
          /\ r.turn = (IF cold THEN 0 ELSE 2)
          /\ r.intent = (IF ~cold /\ phase \in {"intent","sent"} THEN 2 ELSE 0)
          /\ r.marker = disk.marker
          /\ r.queue = (IF uncertain THEN <<Wake>> \o disk.q ELSE disk.q)
          /\ r.shown = shown
          /\ r.warnings = (IF uncertain THEN 1 ELSE 0)
          /\ (r.bytes > 0) = (phase = "sent")
          /\ r.writes = (IF phase = "sent" THEN 1 ELSE 0)
=============================================================================
