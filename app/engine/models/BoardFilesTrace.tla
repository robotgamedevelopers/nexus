---------------------------- MODULE BoardFilesTrace ----------------------------
\* The walk's record (app/tests/engine_board_files_walk.cpp) as a behaviour of BoardFiles.tla.
EXTENDS BoardFiles, BoardFilesTraceData, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "cut"        -> Cut
      [] r.op = "restart"    -> Restart
      [] r.op = "started"    -> Started
      [] r.op = "purge"      -> Purge(Taken)
      [] r.op = "purgecut"   -> PurgeCut(Taken)
      [] r.op = "cleanup"    -> CleanUp
      [] r.op = "aside"      -> SetAside(r.n)
      [] r.op = "revive"     -> Revive(r.n)
      [] r.op = "movefail"   -> MoveFail(r.n)
      [] r.op = "moveput"    -> MovePut(r.n)
      [] r.op = "movecut"    -> MovePutCut(r.n)
      [] r.op = "moveerase"  -> MoveErase(r.n)
      [] r.op = "stage"      -> Stage(r.n)
      [] r.op = "stagecut"   -> StageCut(r.n)
      [] r.op = "posted"     -> Posted(r.n)
      [] r.op = "refused"    -> Refused(r.n)
      [] r.op = "uncertain"  -> Uncertain(r.n, TRUE)
      [] r.op = "take"       -> Take(r.n)
      [] r.op = "save"       -> Save(r.n)
      [] r.op = "copied"     -> Copied(r.n)
      [] r.op = "copiedcut"  -> CopiedCut(r.n)
      [] r.op = "copyfailed" -> CopyFailed(r.n)
      [] OTHER               -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

\* What the store and the directories hold after every step. A start's steps inside open_files are seen from outside
\* only at its end (r.seen is FALSE for them).
Matches == LET r == Trace[cursor] IN
    r.seen => /\ note = r.note
              /\ disk = r.disk
              /\ rec = r.rec
              /\ got = r.got
=============================================================================
