----------------------------- MODULE SshCallTrace -----------------------------
\* A walk of the code (tests/model/ssh_call_walk.cpp: runSshCall over many calls, each failing at a step the walk
\* picks, through a world that records what the code asked of it) replayed in SshCall.tla. Each row is one thing the
\* code did and the world's state after it; the row must be a step the model takes to that state. A row no action takes
\* there is a deadlock (deadlock checking stays on), and the model's invariants are checked on the trace. The model's
\* pc is its own: the code's order is what the rows' order must agree with.
EXTENDS Naturals, Sequences, TLC, SshCallTraceData

VARIABLES action, pc, folder, agent, key, transferred, delivered, i

Q == INSTANCE SshCall WITH Fault <- "none"

ASSUME Len(Trace) >= 1

modelVars == <<action, pc, folder, agent, key, transferred, delivered>>

Step(r) ==
    CASE r.op = "begin"              -> Q!Begin(r.action)
      [] r.op = "folder_ok"          -> Q!MakeFolder(TRUE)
      [] r.op = "folder_fail"        -> Q!MakeFolder(FALSE)
      [] r.op = "known_ok"           -> Q!PlaceKnown(TRUE)
      [] r.op = "known_fail"         -> Q!PlaceKnown(FALSE)
      [] r.op = "agent_ok"           -> Q!StartAgent(TRUE, TRUE)
      [] r.op = "agent_fail"         -> Q!StartAgent(FALSE, FALSE)
      [] r.op = "agent_fail_started" -> Q!StartAgent(FALSE, TRUE)
      [] r.op = "key_ok"             -> Q!LoadKey(TRUE)
      [] r.op = "key_fail"           -> Q!LoadKey(FALSE)
      [] r.op = "pub_ok"             -> Q!ReadPublicKey(TRUE)
      [] r.op = "pub_fail"           -> Q!ReadPublicKey(FALSE)
      [] r.op = "stage_ok"           -> Q!Stage(TRUE)
      [] r.op = "stage_fail"         -> Q!Stage(FALSE)
      [] r.op = "transfer_ok"        -> Q!TransferRan(TRUE)
      [] r.op = "transfer_exit"      -> Q!TransferRan(FALSE)
      [] r.op = "transfer_unstarted" -> Q!TransferUnstarted
      [] r.op = "deliver_ok"         -> Q!Deliver(TRUE)
      [] r.op = "deliver_fail"       -> Q!Deliver(FALSE)
      [] r.op = "stop"               -> Q!Stop
      [] r.op = "remove"             -> Q!Remove
      [] OTHER                       -> FALSE

Is(r) ==
    /\ action' = r.action /\ folder' = r.folder /\ agent' = r.agent /\ key' = r.key
    /\ transferred' = r.transferred /\ delivered' = r.delivered

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
        /\ action = r.action /\ folder = r.folder /\ agent = r.agent /\ key = r.key
        /\ transferred = r.transferred /\ delivered = r.delivered

\* The walk ends every call it begins: at the trace's end the model's call is over too.
EndsIdle == i = Len(Trace) + 1 => pc = "idle"

traceVars == <<modelVars, i>>

TraceInit == Q!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Is(Trace[i]) /\ i' = i + 1

Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
KeyInAgent == Q!KeyInAgent
AgentInFolder == Q!AgentInFolder
TransferWithKey == Q!TransferWithKey
CleanEnd == Q!CleanEnd
DeliverAfterTransfer == Q!DeliverAfterTransfer
==============================================================================
