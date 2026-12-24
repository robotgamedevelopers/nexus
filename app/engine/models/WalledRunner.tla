---------------------------- MODULE WalledRunner ----------------------------
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    ConnSlots,      \* e.g. {1, 2}
    MaxRuns,        \* e.g. 2 (model) or 6 (trace)
    MaxDrainSteps,  \* e.g. 2
    MaxChunks,      \* e.g. 1 or 2
    Fault           \* "none" | "reap_before_sweep" | "retired_stream_leak" | "skip_window_kill"
                    \* | "broker_scratch_early" | "broker_scratch_leak" | "broker_seat_roots"

VARIABLES
    connOpen,                   \* [ConnSlots -> BOOLEAN]
    nextRun,                    \* 0..MaxRuns
    runConn,                    \* [1..MaxRuns -> ConnSlots \cup {0}]
    phase,                      \* [1..MaxRuns -> {"unused","submitted","spawned","registered","draining","completing","done"}]
    cancelRegistered,           \* [1..MaxRuns -> BOOLEAN]
    cancelPending,              \* [1..MaxRuns -> BOOLEAN]
    groupAlive,                 \* [1..MaxRuns -> BOOLEAN]
    leaderExited,               \* [1..MaxRuns -> BOOLEAN]
    leaderReaped,               \* [1..MaxRuns -> BOOLEAN]
    pipesOpen,                  \* [1..MaxRuns -> BOOLEAN]
    drainSteps,                 \* [1..MaxRuns -> 0..MaxDrainSteps]
    chunksEmitted,              \* [1..MaxRuns -> 0..MaxChunks]
    streamQueued,               \* [1..MaxRuns -> 0..MaxChunks]
    retired,                    \* [1..MaxRuns -> BOOLEAN]
    streamDeliveredAfterRetire, \* [1..MaxRuns -> BOOLEAN]
    replyDecided,               \* [1..MaxRuns -> BOOLEAN]
    replyQueued,                \* [1..MaxRuns -> BOOLEAN]
    repliesDelivered,           \* [1..MaxRuns -> 0..2]
    \* BrokerOwned runs (row 1.12): the broker's own gh and ssh, under a wall of their own.
    brokerRun,                  \* [1..MaxRuns -> BOOLEAN]  chosen at submit
    scratch,                    \* [1..MaxRuns -> {"none","made","removed"}]  the run's scratch directory
    seatRootsGranted            \* [1..MaxRuns -> BOOLEAN]  the plan granted the caller seat's roots

vars == <<connOpen, nextRun, runConn, phase, cancelRegistered, cancelPending,
          groupAlive, leaderExited, leaderReaped, pipesOpen, drainSteps,
          chunksEmitted, streamQueued, retired, streamDeliveredAfterRetire,
          replyDecided, replyQueued, repliesDelivered, brokerRun, scratch, seatRootsGranted>>

brokerVars == <<brokerRun, scratch, seatRootsGranted>>

Runs == 1..MaxRuns
Scratch == {"none", "made", "removed"}

\* The scratch directory goes once the run's program has ended (the worker, after the backend returns).
RemoveScratch(r) ==
    scratch' = [scratch EXCEPT ![r] =
        IF brokerRun[r] /\ Fault /= "broker_scratch_leak" THEN "removed" ELSE scratch[r]]
Phases == {"unused", "submitted", "spawned", "registered", "draining", "completing", "done"}

Init ==
    /\ connOpen = [c \in ConnSlots |-> FALSE]
    /\ nextRun = 0
    /\ runConn = [r \in Runs |-> 0]
    /\ phase = [r \in Runs |-> "unused"]
    /\ cancelRegistered = [r \in Runs |-> FALSE]
    /\ cancelPending = [r \in Runs |-> FALSE]
    /\ groupAlive = [r \in Runs |-> FALSE]
    /\ leaderExited = [r \in Runs |-> FALSE]
    /\ leaderReaped = [r \in Runs |-> FALSE]
    /\ pipesOpen = [r \in Runs |-> FALSE]
    /\ drainSteps = [r \in Runs |-> 0]
    /\ chunksEmitted = [r \in Runs |-> 0]
    /\ streamQueued = [r \in Runs |-> 0]
    /\ retired = [r \in Runs |-> FALSE]
    /\ streamDeliveredAfterRetire = [r \in Runs |-> FALSE]
    /\ replyDecided = [r \in Runs |-> FALSE]
    /\ replyQueued = [r \in Runs |-> FALSE]
    /\ repliesDelivered = [r \in Runs |-> 0]
    /\ brokerRun = [r \in Runs |-> FALSE]
    /\ scratch = [r \in Runs |-> "none"]
    /\ seatRootsGranted = [r \in Runs |-> FALSE]

OpenConn(c) ==
    /\ c \in ConnSlots
    /\ ~connOpen[c]
    /\ connOpen' = [connOpen EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<nextRun, runConn, phase, cancelRegistered, cancelPending,
                   groupAlive, leaderExited, leaderReaped, pipesOpen, drainSteps,
                   chunksEmitted, streamQueued, retired, streamDeliveredAfterRetire,
                   replyDecided, replyQueued, repliesDelivered>>
    /\ UNCHANGED brokerVars

\* Closing a connection retires every active run on c, purges queued stream chunks
\* and pending replies, and kills any registered live process group immediately.
CloseConn(c) ==
    /\ c \in ConnSlots
    /\ connOpen[c]
    /\ connOpen' = [connOpen EXCEPT ![c] = FALSE]
    /\ cancelPending' = [r \in Runs |->
        IF runConn[r] = c /\ phase[r] \notin {"unused", "done"} THEN TRUE ELSE cancelPending[r]]
    /\ retired' = [r \in Runs |->
        IF runConn[r] = c /\ phase[r] /= "unused"
        THEN IF Fault = "retired_stream_leak" THEN retired[r] ELSE TRUE
        ELSE retired[r]]
    /\ streamQueued' = [r \in Runs |->
        IF runConn[r] = c /\ Fault /= "retired_stream_leak" THEN 0 ELSE streamQueued[r]]
    /\ groupAlive' = [r \in Runs |->
        IF runConn[r] = c /\ cancelRegistered[r] /\ groupAlive[r] THEN FALSE ELSE groupAlive[r]]
    /\ leaderExited' = [r \in Runs |->
        IF runConn[r] = c /\ cancelRegistered[r] /\ groupAlive[r] THEN TRUE ELSE leaderExited[r]]
    /\ replyDecided' = [r \in Runs |->
        IF runConn[r] = c /\ phase[r] \notin {"unused", "done"} THEN TRUE ELSE replyDecided[r]]
    /\ replyQueued' = [r \in Runs |->
        IF runConn[r] = c THEN FALSE ELSE replyQueued[r]]
    /\ UNCHANGED <<nextRun, runConn, phase, cancelRegistered, leaderReaped,
                   pipesOpen, drainSteps, chunksEmitted, streamDeliveredAfterRetire,
                   repliesDelivered>>
    /\ UNCHANGED brokerVars

\* b: a BrokerOwned run. Its plan grants no seat root; a seat run grants its seat's roots. The plan is made here to
\* check the request, and given up at once: the run, which may wait for a worker, has no scratch directory yet.
SubmitRun(c, b) ==
    /\ c \in ConnSlots
    /\ b \in BOOLEAN
    /\ connOpen[c]
    /\ nextRun < MaxRuns
    /\ LET r == nextRun + 1 IN
       /\ nextRun' = r
       /\ runConn' = [runConn EXCEPT ![r] = c]
       /\ phase' = [phase EXCEPT ![r] = "submitted"]
       /\ brokerRun' = [brokerRun EXCEPT ![r] = b]
       /\ UNCHANGED scratch
       /\ seatRootsGranted' = [seatRootsGranted EXCEPT ![r] = IF b THEN Fault = "broker_seat_roots" ELSE TRUE]
       /\ UNCHANGED <<connOpen, cancelRegistered, cancelPending, groupAlive,
                      leaderExited, leaderReaped, pipesOpen, drainSteps,
                      chunksEmitted, streamQueued, retired, streamDeliveredAfterRetire,
                      replyDecided, replyQueued, repliesDelivered>>

\* The run's start, on the worker: its plan is made again (a broker run's scratch directory with it) and its program
\* spawned; a run cancelled before its start never makes one.
\* Worker spawns child process group before registering live cancel hook (opening the spawn-to-register window).
SpawnProcess(r) ==
    /\ r \in Runs
    /\ phase[r] = "submitted"
    /\ IF cancelPending[r]
       THEN /\ phase' = [phase EXCEPT ![r] = "completing"]
            /\ UNCHANGED <<groupAlive, pipesOpen>>
            /\ UNCHANGED scratch
       ELSE /\ phase' = [phase EXCEPT ![r] = "spawned"]
            /\ groupAlive' = [groupAlive EXCEPT ![r] = TRUE]
            /\ pipesOpen' = [pipesOpen EXCEPT ![r] = TRUE]
            /\ scratch' = [scratch EXCEPT ![r] = IF brokerRun[r] THEN "made" ELSE "none"]
    /\ UNCHANGED <<brokerRun, seatRootsGranted>>
    /\ UNCHANGED <<connOpen, nextRun, runConn, cancelRegistered, cancelPending,
                   leaderExited, leaderReaped, drainSteps, chunksEmitted,
                   streamQueued, retired, streamDeliveredAfterRetire,
                   replyDecided, replyQueued, repliesDelivered>>

\* Behavior 1: register_live_cancel checks whether cancel/timeout arrived in the spawn-to-register window.
\* If already cancelled, it immediately sweeps the group and transitions straight to bounded final drain.
RegisterLiveCancel(r) ==
    /\ r \in Runs
    /\ phase[r] = "spawned"
    /\ IF cancelPending[r]
       THEN /\ cancelRegistered' = [cancelRegistered EXCEPT ![r] = FALSE]
            /\ IF Fault = "skip_window_kill"
               THEN /\ UNCHANGED <<groupAlive, leaderExited, leaderReaped>>
               ELSE /\ groupAlive' = [groupAlive EXCEPT ![r] = FALSE]
                    /\ leaderExited' = [leaderExited EXCEPT ![r] = TRUE]
                    /\ leaderReaped' = [leaderReaped EXCEPT ![r] = TRUE]
            /\ phase' = [phase EXCEPT ![r] = "draining"]
            /\ drainSteps' = [drainSteps EXCEPT ![r] = 0]
       ELSE /\ cancelRegistered' = [cancelRegistered EXCEPT ![r] = TRUE]
            /\ phase' = [phase EXCEPT ![r] = "registered"]
            /\ UNCHANGED <<groupAlive, leaderExited, leaderReaped, drainSteps>>
    /\ UNCHANGED <<connOpen, nextRun, runConn, cancelPending, pipesOpen,
                   chunksEmitted, streamQueued, retired, streamDeliveredAfterRetire,
                   replyDecided, replyQueued, repliesDelivered>>
    /\ UNCHANGED brokerVars

\* Cancel or deadline expiry can arrive in ANY active phase, including "spawned" (before RegisterLiveCancel)!
CancelOrTimeout(r) ==
    /\ r \in Runs
    /\ phase[r] \in {"submitted", "spawned", "registered", "draining"}
    /\ ~cancelPending[r]
    /\ cancelPending' = [cancelPending EXCEPT ![r] = TRUE]
    /\ retired' = [retired EXCEPT ![r] = IF Fault = "retired_stream_leak" THEN retired[r] ELSE TRUE]
    /\ streamQueued' = [streamQueued EXCEPT ![r] = IF Fault = "retired_stream_leak" THEN streamQueued[r] ELSE 0]
    /\ IF cancelRegistered[r] /\ groupAlive[r]
       THEN /\ groupAlive' = [groupAlive EXCEPT ![r] = FALSE]
            /\ leaderExited' = [leaderExited EXCEPT ![r] = TRUE]
       ELSE /\ UNCHANGED <<groupAlive, leaderExited>>
    /\ IF ~replyDecided[r]
       THEN /\ replyDecided' = [replyDecided EXCEPT ![r] = TRUE]
            /\ replyQueued' = [replyQueued EXCEPT ![r] = connOpen[runConn[r]]]
       ELSE /\ UNCHANGED <<replyDecided, replyQueued>>
    \* Reversed witness: removing the scratch directory when the cancel arrives, not when the program has ended.
    /\ scratch' = [scratch EXCEPT ![r] =
        IF Fault = "broker_scratch_early" /\ scratch[r] = "made" THEN "removed" ELSE scratch[r]]
    /\ UNCHANGED <<brokerRun, seatRootsGranted>>
    /\ UNCHANGED <<connOpen, nextRun, runConn, phase, cancelRegistered, leaderReaped,
                   pipesOpen, drainSteps, chunksEmitted, streamDeliveredAfterRetire,
                   repliesDelivered>>

\* Behavior 2: Leader exits (waitid WNOWAIT detects zombie) while background group members stay alive.
LeaderExitGroupAlive(r) ==
    /\ r \in Runs
    /\ phase[r] = "registered"
    /\ ~leaderExited[r]
    /\ groupAlive[r]
    /\ leaderExited' = [leaderExited EXCEPT ![r] = TRUE]
    /\ UNCHANGED <<connOpen, nextRun, runConn, phase, cancelRegistered, cancelPending,
                   groupAlive, leaderReaped, pipesOpen, drainSteps, chunksEmitted,
                   streamQueued, retired, streamDeliveredAfterRetire,
                   replyDecided, replyQueued, repliesDelivered>>
    /\ UNCHANGED brokerVars

\* Behavior 3: Sweep process group (kill_group) strictly BEFORE reaping the zombie leader.
SweepGroupBeforeReap(r) ==
    /\ r \in Runs
    /\ phase[r] = "registered"
    /\ leaderExited[r]
    /\ groupAlive[r]
    /\ ~leaderReaped[r]
    /\ groupAlive' = [groupAlive EXCEPT ![r] = FALSE]
    /\ UNCHANGED <<connOpen, nextRun, runConn, phase, cancelRegistered, cancelPending,
                   leaderExited, leaderReaped, pipesOpen, drainSteps, chunksEmitted,
                   streamQueued, retired, streamDeliveredAfterRetire,
                   replyDecided, replyQueued, repliesDelivered>>
    /\ UNCHANGED brokerVars

ReapLeader(r) ==
    /\ r \in Runs
    /\ phase[r] = "registered"
    /\ leaderExited[r]
    /\ ~leaderReaped[r]
    /\ IF Fault = "reap_before_sweep"
       THEN TRUE
       ELSE ~groupAlive[r]
    /\ leaderReaped' = [leaderReaped EXCEPT ![r] = TRUE]
    /\ phase' = [phase EXCEPT ![r] = "draining"]
    /\ drainSteps' = [drainSteps EXCEPT ![r] = 0]
    /\ cancelRegistered' = [cancelRegistered EXCEPT ![r] = FALSE]
    /\ UNCHANGED <<connOpen, nextRun, runConn, cancelPending, groupAlive, leaderExited,
                   pipesOpen, chunksEmitted, streamQueued, retired,
                   streamDeliveredAfterRetire, replyDecided, replyQueued, repliesDelivered>>
    /\ UNCHANGED brokerVars

\* Behavior 4: Bounded final pipe drain after leader reap (at most MaxDrainSteps slices).
FinalPipeDrainStep(r, hitEof) ==
    /\ r \in Runs
    /\ hitEof \in BOOLEAN
    /\ phase[r] = "draining"
    /\ pipesOpen[r]
    /\ drainSteps[r] < MaxDrainSteps
    /\ drainSteps' = [drainSteps EXCEPT ![r] = drainSteps[r] + 1]
    /\ pipesOpen' = [pipesOpen EXCEPT ![r] = ~hitEof]
    /\ UNCHANGED <<connOpen, nextRun, runConn, phase, cancelRegistered, cancelPending,
                   groupAlive, leaderExited, leaderReaped, chunksEmitted,
                   streamQueued, retired, streamDeliveredAfterRetire,
                   replyDecided, replyQueued, repliesDelivered>>
    /\ UNCHANGED brokerVars

ClosePipesAndFinishWorker(r) ==
    /\ r \in Runs
    /\ phase[r] = "draining"
    /\ (~pipesOpen[r] \/ drainSteps[r] = MaxDrainSteps)
    /\ pipesOpen' = [pipesOpen EXCEPT ![r] = FALSE]
    /\ phase' = [phase EXCEPT ![r] = "completing"]
    /\ RemoveScratch(r)
    /\ UNCHANGED <<brokerRun, seatRootsGranted>>
    /\ IF ~replyDecided[r]
       THEN /\ replyDecided' = [replyDecided EXCEPT ![r] = TRUE]
            /\ replyQueued' = [replyQueued EXCEPT ![r] = connOpen[runConn[r]]]
       ELSE /\ UNCHANGED <<replyDecided, replyQueued>>
    /\ UNCHANGED <<connOpen, nextRun, runConn, cancelRegistered, cancelPending,
                   groupAlive, leaderExited, leaderReaped, drainSteps,
                   chunksEmitted, streamQueued, retired, streamDeliveredAfterRetire,
                   repliesDelivered>>

\* Behavior 5: Worker emits streaming output chunk; retired runs drop chunks on enqueue and on loop drain.
EmitStreamChunk(r) ==
    /\ r \in Runs
    /\ phase[r] \in {"spawned", "registered", "draining"}
    /\ pipesOpen[r]
    /\ chunksEmitted[r] < MaxChunks
    /\ chunksEmitted' = [chunksEmitted EXCEPT ![r] = chunksEmitted[r] + 1]
    /\ IF ~retired[r] \/ Fault = "retired_stream_leak"
       THEN streamQueued' = [streamQueued EXCEPT ![r] = streamQueued[r] + 1]
       ELSE UNCHANGED streamQueued
    /\ UNCHANGED <<connOpen, nextRun, runConn, phase, cancelRegistered, cancelPending,
                   groupAlive, leaderExited, leaderReaped, pipesOpen, drainSteps,
                   retired, streamDeliveredAfterRetire, replyDecided, replyQueued,
                   repliesDelivered>>
    /\ UNCHANGED brokerVars

DrainStreamOnLoop(r) ==
    /\ r \in Runs
    /\ streamQueued[r] > 0
    /\ streamQueued' = [streamQueued EXCEPT ![r] = 0]
    /\ IF retired[r] \/ ~connOpen[runConn[r]] \/ cancelPending[r]
       THEN IF Fault = "retired_stream_leak"
            THEN streamDeliveredAfterRetire' = [streamDeliveredAfterRetire EXCEPT ![r] = TRUE]
            ELSE UNCHANGED streamDeliveredAfterRetire
       ELSE UNCHANGED streamDeliveredAfterRetire
    /\ UNCHANGED <<connOpen, nextRun, runConn, phase, cancelRegistered, cancelPending,
                   groupAlive, leaderExited, leaderReaped, pipesOpen, drainSteps,
                   chunksEmitted, retired, replyDecided, replyQueued, repliesDelivered>>
    /\ UNCHANGED brokerVars

DeliverCompletion(r) ==
    /\ r \in Runs
    /\ replyQueued[r]
    /\ (phase[r] = "completing" \/ cancelPending[r])
    /\ replyQueued' = [replyQueued EXCEPT ![r] = FALSE]
    /\ streamQueued' = [streamQueued EXCEPT ![r] = 0]
    /\ retired' = [retired EXCEPT ![r] = TRUE]
    /\ repliesDelivered' = [repliesDelivered EXCEPT ![r] =
        IF connOpen[runConn[r]] THEN repliesDelivered[r] + 1 ELSE repliesDelivered[r]]
    /\ phase' = [phase EXCEPT ![r] = IF phase[r] = "completing" THEN "done" ELSE phase[r]]
    /\ UNCHANGED <<connOpen, nextRun, runConn, cancelRegistered, cancelPending,
                   groupAlive, leaderExited, leaderReaped, pipesOpen, drainSteps,
                   chunksEmitted, streamDeliveredAfterRetire, replyDecided>>
    /\ UNCHANGED brokerVars

ReclaimCompletedWorker(r) ==
    /\ r \in Runs
    /\ phase[r] = "completing"
    /\ ~replyQueued[r]
    /\ phase' = [phase EXCEPT ![r] = "done"]
    /\ retired' = [retired EXCEPT ![r] = TRUE]
    /\ streamQueued' = [streamQueued EXCEPT ![r] = 0]
    /\ UNCHANGED <<connOpen, nextRun, runConn, cancelRegistered, cancelPending,
                   groupAlive, leaderExited, leaderReaped, pipesOpen, drainSteps,
                   chunksEmitted, streamDeliveredAfterRetire, replyDecided,
                   replyQueued, repliesDelivered>>
    /\ UNCHANGED brokerVars

Next ==
    \/ \E c \in ConnSlots : OpenConn(c) \/ CloseConn(c) \/ \E b \in BOOLEAN : SubmitRun(c, b)
    \/ \E r \in Runs :
        \/ SpawnProcess(r)
        \/ RegisterLiveCancel(r)
        \/ CancelOrTimeout(r)
        \/ LeaderExitGroupAlive(r)
        \/ SweepGroupBeforeReap(r)
        \/ ReapLeader(r)
        \/ \E eof \in BOOLEAN : FinalPipeDrainStep(r, eof)
        \/ ClosePipesAndFinishWorker(r)
        \/ EmitStreamChunk(r)
        \/ DrainStreamOnLoop(r)
        \/ DeliverCompletion(r)
        \/ ReclaimCompletedWorker(r)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ connOpen \in [ConnSlots -> BOOLEAN]
    /\ nextRun \in 0..MaxRuns
    /\ runConn \in [Runs -> ConnSlots \cup {0}]
    /\ phase \in [Runs -> Phases]
    /\ cancelRegistered \in [Runs -> BOOLEAN]
    /\ cancelPending \in [Runs -> BOOLEAN]
    /\ groupAlive \in [Runs -> BOOLEAN]
    /\ leaderExited \in [Runs -> BOOLEAN]
    /\ leaderReaped \in [Runs -> BOOLEAN]
    /\ pipesOpen \in [Runs -> BOOLEAN]
    /\ drainSteps \in [Runs -> 0..MaxDrainSteps]
    /\ chunksEmitted \in [Runs -> 0..MaxChunks]
    /\ streamQueued \in [Runs -> 0..MaxChunks]
    /\ retired \in [Runs -> BOOLEAN]
    /\ streamDeliveredAfterRetire \in [Runs -> BOOLEAN]
    /\ replyDecided \in [Runs -> BOOLEAN]
    /\ replyQueued \in [Runs -> BOOLEAN]
    /\ repliesDelivered \in [Runs -> 0..2]
    /\ brokerRun \in [Runs -> BOOLEAN]
    /\ scratch \in [Runs -> Scratch]
    /\ seatRootsGranted \in [Runs -> BOOLEAN]

\* Invariant 1: Every run delivers at most one completion reply.
AtMostOneReply ==
    \A r \in Runs : repliesDelivered[r] <= 1

\* Invariant 2: Leader is NEVER reaped while its process group is still alive (prevents PGID reuse & orphan daemons).
NoReapWhileGroupAlive ==
    \A r \in Runs : leaderReaped[r] => ~groupAlive[r]

\* Invariant 3: No worker finishes or completes with a live process group or open pipes.
NoCompletionWithLiveGroup ==
    \A r \in Runs : phase[r] \in {"completing", "done"} => (~groupAlive[r] /\ ~pipesOpen[r])

\* Invariant 4: Final pipe drain is strictly bounded by MaxDrainSteps.
BoundedFinalDrain ==
    \A r \in Runs : drainSteps[r] <= MaxDrainSteps

\* Invariant 5: Streaming output (on_output) is NEVER delivered for a retired, cancelled, or closed-connection run.
NoStreamAfterRetire ==
    \A r \in Runs : ~streamDeliveredAfterRetire[r]

\* Invariant 6 (BrokerOwned): only a broker run has a scratch directory.
ScratchOnlyForBrokerRuns ==
    \A r \in Runs : ~brokerRun[r] => scratch[r] = "none"

\* Invariant 7 (BrokerOwned): the scratch directory is never removed under a live program or open pipes.
ScratchOutlivesProgram ==
    \A r \in Runs : scratch[r] = "removed" => (~groupAlive[r] /\ ~pipesOpen[r])

\* Invariant 8 (BrokerOwned): a run that has finished, or waits for its start, has no scratch directory.
NoScratchLeak ==
    \A r \in Runs : (brokerRun[r] /\ phase[r] \in {"submitted", "completing", "done"}) => scratch[r] # "made"

\* Invariant 9 (BrokerOwned): a broker run is never granted the caller seat's roots.
BrokerRunsGetNoSeatRoots ==
    \A r \in Runs : brokerRun[r] => ~seatRootsGranted[r]

=============================================================================
