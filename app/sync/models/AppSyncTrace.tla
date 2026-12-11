--------------------------- MODULE AppSyncTrace ---------------------------
(* Trace validation: TLC checks that one run of real nexus::app::sync::{ServerSync, WindowSync}
   over A2 Store and named channels (app/sync/tests/sync_walk.cpp) is a valid behavior of
   AppSync.tla and satisfies every AppSync safety invariant alongside Matches. *)
EXTENDS AppSync, AppSyncTraceData, TLC

VARIABLE cursor, ooRefused, verRefused, failedCmds, ooAcks, phantomAcks
allVars == <<cursor, ooRefused, verRefused, failedCmds, ooAcks, phantomAcks, vars>>

ApplyWatermark(wm) ==
    /\ srvKnown = "hello"
    /\ srvLastCmd' = Max2(srvLastCmd, wm)
    /\ srvDrained' = [srvDrained EXCEPT ![clientEpoch] = Max2(@, wm)]
    /\ UNCHANGED <<winCmdVars, wireCmdVars, srvKnown, srvMemFailed, srvHeld, cmdExecCount,
                   srvDurableLastCmd, srvOutcome, storeVars, streamVars, badVars, ctlVars>>

Step(r) ==
    /\ ooRefused' = r.ooRefused
    /\ verRefused' = r.verRefused
    /\ failedCmds' = r.failedCmds
    /\ ooAcks' = r.ooAcks
    /\ phantomAcks' = r.phantomAcks
    /\ CASE r.op = "stage"           -> StageStoreTx /\ Keep
         [] r.op = "commit"          -> CommitStoreTx /\ srvStore'[r.k] = srvSeq + 1 /\ Keep
         [] r.op = "commit_dedup"    -> CommitDedupTx /\ Keep
         [] r.op = "compact"         -> ( /\ compacts < MaxCompacts /\ srvFloor <= srvSeq
                                          /\ r.seq >= srvFloor /\ r.seq <= srvSeq + 1
                                          /\ srvFloor' = r.seq /\ compacts' = compacts + 1
                                          /\ UNCHANGED <<srvSeq, srvStore, srvLog, stagedPending,
                                                         streamVars, badVars, cmdVars, ctlVars>> /\ Keep )
         [] r.op = "srv_catchup"     -> ServerResumeCatchUp /\ Keep
         [] r.op = "win_apply_delta" -> WindowApplyDelta /\ winApplied' = r.seq /\ Keep
         [] r.op = "win_apply_snap"  -> WindowApplySnapshot /\ Keep
         [] r.op = "win_send_hello"  -> WindowSendHello /\ Keep
         [] r.op = "win_send_cmd"    -> WindowSendCmd /\ Keep
         [] r.op = "win_flush"       -> WindowFlush /\ Keep
         [] r.op = "win_recv_ack"    -> WindowRecvAck /\ (~\E a \in ackWire' : a.c = r.c) /\ Keep
         [] r.op = "srv_recv_hello"  -> ServerRecvHello /\ Keep
         [] r.op = "srv_watermark"   -> ApplyWatermark(r.wm) /\ Keep
         [] r.op = "srv_exec_ok"     -> ServerExecCmd /\ srvLastCmd' = r.c /\ srvOutcome'[<<clientEpoch, r.c>>] = "ok" /\ Keep
         [] r.op = "srv_exec_fail"   -> ServerExecCmd /\ srvDurableLastCmd'[clientEpoch] = r.c /\ srvOutcome'[<<clientEpoch, r.c>>] = "failed" /\ Keep
         [] r.op = "srv_exec_dedup"  -> (LET last == IF srvKnown = "none" THEN srvDurableLastCmd[clientEpoch] ELSE srvLastCmd
                                         IN ServerExecCmd /\ r.c <= last /\ Keep)
         [] r.op = "srv_park_cmd"    -> ServerExecCmd /\ srvKnown' = "cmd" /\ r.c \in srvHeld' /\ Keep
         [] r.op = "wire_inject_cmd" -> ( /\ cmdWire' = cmdWire \cup {r.c}
                                          /\ UNCHANGED <<winCmdVars, ackWire, helloWire, srvCmdVars, durVars,
                                                         storeVars, streamVars, badVars, ctlVars, oldVars, qVars>> )
         [] r.op = "oo"              -> UNCHANGED vars
         [] r.op = "verfail"         -> UNCHANGED vars
         [] r.op = "handover"        -> SwapHandover /\ Keep
         [] r.op = "link_drop"       -> LinkDrop /\ NewLink
         [] r.op = "srv_restart"     -> ServerRestart /\ NewLink
         [] r.op = "takeover"        -> SessionTaken /\ NewLink
         [] OTHER                    -> FALSE

TraceInit ==
    /\ Init
    /\ cursor = 1
    /\ ooRefused = 0
    /\ verRefused = 0
    /\ failedCmds = 0
    /\ ooAcks = 0
    /\ phantomAcks = 0

TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    r.observed =>
        /\ srvSeq = r.srvSeq
        /\ srvFloor = (IF r.srvFloor = 0 THEN 1 ELSE r.srvFloor)
        /\ srvStore["k0"] = r.srvStore.k0
        /\ srvStore["k1"] = r.srvStore.k1
        /\ srvStore["k2"] = r.srvStore.k2
        /\ srvStore["k3"] = r.srvStore.k3
        /\ srvStore["cmd"] = r.srvStore.cmd
        /\ winApplied = r.winApplied
        /\ winReplica["k0"] = r.winReplica.k0
        /\ winReplica["k1"] = r.winReplica.k1
        /\ winReplica["k2"] = r.winReplica.k2
        /\ winReplica["k3"] = r.winReplica.k3
        /\ winReplica["cmd"] = r.winReplica.cmd
        /\ winNextCmd = r.winNextCmd
        /\ Cardinality(winPendingCmds) = r.pending
        /\ Watermark = r.wm
        /\ srvLastCmd = r.srvLastCmd
        /\ clientEpoch = r.clientEpoch
        /\ (\A c \in 1..Len(r.cmdExecs) : cmdExecCount[<<clientEpoch, c>>] = r.cmdExecs[c])
        /\ ooRefused = r.ooRefused
        /\ verRefused = r.verRefused
        /\ failedCmds = r.failedCmds
        /\ ooAcks = 0
        /\ phantomAcks = 0
=============================================================================
