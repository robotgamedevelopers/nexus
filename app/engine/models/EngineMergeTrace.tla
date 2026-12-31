------------------------- MODULE EngineMergeTrace -------------------------
(* Trace validation: a seeded walk over the real engine
   (app/tests/engine_merge_walk.cpp) is a behaviour of
   EngineMerge.tla. Each record is what the engine holds once an act is
   done: the merge record in the store (its phase, its sources and what
   their stops dropped, the held prompts, whether the opening went out),
   the bus's open and archived sessions, and every session's turn and
   queue. Four seeds walk the one merge's endings: its summary completes,
   /clear ends it, archiving the merged session fails it, and a crash
   mid-merge resumes the pass.

   One engine act is one model path, but a merge runs several model steps
   in one dispatch (the record, the merged session, every stop and archive,
   the pass start), and a restart settles what it finds (a resume, a
   failure, or nothing left to do). Each op below is that whole path over
   the explicit state: its guards and steps read exactly as the model's
   own actions do, and a guard missed proposes the state as it stands,
   which Holds then refuses. What the model leaves to ghosts (owed, gave,
   kept, after) is fixed along the walk: owed is what the merge took down,
   gave and kept what the one failure latched, after what was typed since
   (the walk types nothing once a merge failed). answered rides with
   opened: only completing opens.

   Out of the walk's reach, by construction: prompts to the pass are
   refused with no state change, and the walk sends none; /close all has
   no model path, and the desktop test
   (engine_desktop_merge_close_all_test.cpp) walks it instead; the walk
   merges one session, since a second session has no model path to be made
   on. *)
EXTENDS EngineMerge, EngineMergeTraceData

VARIABLE i
traceVars == <<vars, i>>

mkState == [phase |-> phase, open |-> open, arch |-> arch, src |-> src, new |-> new,
            pass |-> pass, turn |-> turn, stopped |-> stopped, dropped |-> dropped, owed |-> owed,
            gave |-> gave, kept |-> kept, after |-> after, queued |-> queued, held |-> held,
            opened |-> opened, answered |-> answered, back |-> back, fresh |-> fresh,
            lives |-> lives, passruns |-> passruns, crashes |-> crashes]

FromRec(t) ==
    /\ phase' = t.phase /\ open' = t.open /\ arch' = t.arch /\ src' = t.src
    /\ new' = t.new /\ pass' = t.pass /\ turn' = t.turn /\ stopped' = t.stopped
    /\ dropped' = t.dropped /\ owed' = t.owed /\ gave' = t.gave /\ kept' = t.kept
    /\ after' = t.after /\ queued' = t.queued /\ held' = t.held /\ opened' = t.opened
    /\ answered' = t.answered /\ back' = t.back /\ fresh' = t.fresh /\ lives' = t.lives
    /\ passruns' = t.passruns /\ crashes' = t.crashes

\* A typed prompt opens the turn or queues, as Type does.
Send(cur, r) ==
    IF /\ r.id \in cur.open
       /\ Cardinality(cur.open) < MaxId
       /\ cur.queued[r.id] = 0
       /\ cur.phase # "merging"
       /\ IF cur.phase = "summarizing" /\ r.id = cur.new THEN cur.held < MaxHeld ELSE TRUE
    THEN IF cur.phase = "summarizing" /\ r.id = cur.new THEN [cur EXCEPT !.held = cur.held + 1]
         ELSE IF r.id \in cur.turn
              THEN [cur EXCEPT !.queued = [cur.queued EXCEPT ![r.id] = @ + 1],
                               !.after = IF cur.phase = "failed"
                                          THEN [cur.after EXCEPT ![r.id] = @ + 1]
                                          ELSE cur.after]
              ELSE [cur EXCEPT !.turn = cur.turn \cup {r.id}]
    ELSE cur

\* A prompt typed to the merged session while the pass runs, as TypeHeld does.
Hold(cur, r) ==
    IF /\ r.id \in cur.open
       /\ cur.phase = "summarizing"
       /\ r.id = cur.new
       /\ cur.held < MaxHeld
    THEN [cur EXCEPT !.held = cur.held + 1]
    ELSE cur

\* /merge in one dispatch: the record, the merged session, every stop and
\* archive, the pass start; as Merge, MkNew, every StopArchive, PassStart.
MergeFull(cur, r) ==
    LET N == r.new P == r.pass
    IN IF /\ cur.phase = "none"
          /\ cur.new = NoId
          /\ cur.pass = NoId
          /\ N \in Ids /\ N \notin (cur.open \cup cur.arch)
          /\ P \in Ids /\ P \notin (((cur.open \cup {N}) \ cur.open) \cup (cur.arch \cup cur.open))
          /\ cur.open \cap cur.stopped = {}
       THEN [cur EXCEPT !.phase = "summarizing",
                        !.src = cur.open,
                        !.dropped = cur.queued,
                        !.owed = cur.queued,
                        !.turn = ((cur.turn \cup cur.open) \ cur.open) \cup {P},
                        !.gave = Zero,
                        !.kept = Zero,
                        !.after = Zero,
                        !.new = N,
                        !.open = (((cur.open \cup {N}) \ cur.open) \cup {P}),
                        !.arch = cur.arch \cup cur.open,
                        !.stopped = cur.stopped \cup cur.open,
                        !.queued = [j \in Ids |-> IF j \in cur.open THEN 0 ELSE cur.queued[j]],
                        !.pass = P,
                        !.answered = FALSE,
                        !.fresh = cur.fresh \cup {N},
                        !.passruns = cur.passruns + 1]
       ELSE cur

\* The pass answered and the opening went out, as Answer then Complete.
TraceAnswer(cur, r) ==
    IF /\ cur.phase = "summarizing"
       /\ cur.pass \in cur.open
       /\ cur.pass \in cur.turn
    THEN LET P == cur.pass N == cur.new
         IN [cur EXCEPT !.phase = "done",
                        !.open = (cur.open \ {P}) \cup {N},
                        !.arch = cur.arch \cup {P},
                        !.turn = (cur.turn \ {P}) \cup {N},
                        !.opened = TRUE,
                        !.answered = TRUE,
                        !.queued = [cur.queued EXCEPT ![N] = @ + cur.held],
                        !.held = 0]
    ELSE cur

\* /clear in the merged session ends the merge with no summary, as Clear.
TraceClear(cur, r) ==
    IF cur.phase = "summarizing"
    THEN [cur EXCEPT !.open = cur.open \ {cur.pass},
                     !.arch = cur.arch \cup {cur.pass},
                     !.turn = cur.turn \ {cur.pass},
                     !.phase = "done"]
    ELSE cur

\* A source loaded back mid-pass, as LoadBack does.
TraceLoadBack(cur, r) ==
    IF /\ cur.phase \in {"merging", "summarizing"}
       /\ r.id \in cur.src
       /\ r.id \in cur.arch
    THEN [cur EXCEPT !.arch = cur.arch \ {r.id},
                     !.open = cur.open \cup {r.id},
                     !.back = cur.back \cup {r.id}]
    ELSE cur

\* The merged session archived mid-pass fails the merge at the next start,
\* as LoseNew then Restart do.
LoseNewRestart(cur, r) ==
    IF /\ cur.phase = "summarizing"
       /\ cur.new \in cur.open
    THEN LET G == cur.src \cap cur.arch
             opened1 == (cur.open \cup G) \ {cur.new}
             archived1 == (cur.arch \cup {cur.new}) \ cur.src
         IN [cur EXCEPT !.open = IF cur.pass \in opened1 THEN opened1 \ {cur.pass} ELSE opened1,
                        !.arch = IF cur.pass \in opened1 THEN archived1 \cup {cur.pass} ELSE archived1,
                        !.turn = IF cur.pass \in opened1 THEN cur.turn \ {cur.pass} ELSE cur.turn,
                        !.queued = [j \in Ids |-> IF j \in G THEN cur.dropped[j] ELSE cur.queued[j]],
                        !.gave = [j \in Ids |-> IF j \in G THEN cur.dropped[j] ELSE cur.gave[j]],
                        !.kept = [j \in Ids |-> IF j \in G THEN 0 ELSE cur.queued[j]],
                        !.phase = "failed",
                        !.lives = cur.lives + 1,
                        !.crashes = cur.crashes + 1]
    ELSE cur

\* A clean restart settles nothing: the merge is done or failed, or the
\* pass is still running. A restart that settles is its own op.
RestartOnly(cur, r) ==
    IF cur.crashes < MaxCrashes
    THEN [cur EXCEPT !.crashes = cur.crashes + 1, !.lives = cur.lives + 1]
    ELSE cur

\* The crash came before any archive: the merge fails whole at the next
\* start, as Restart then Fail do.
CutFailFull(cur, r) ==
    LET N == r.new
        p0 == [cur EXCEPT !.phase = "merging",
                          !.src = cur.open,
                          !.dropped = cur.queued,
                          !.owed = cur.queued,
                          !.turn = cur.turn \cup cur.open,
                          !.gave = Zero,
                          !.kept = Zero,
                          !.after = Zero,
                          !.new = N,
                          !.open = cur.open \cup {N},
                          !.fresh = cur.fresh \cup {N}]
        p == [p0 EXCEPT !.lives = p0.lives + 1, !.crashes = p0.crashes + 1]
        G == p.src \cap p.arch
        opened1 == p.open \cup G
        archived1 == p.arch \ p.src
    IN IF /\ cur.phase = "none"
          /\ cur.new = NoId
          /\ N \in Ids /\ N \notin (cur.open \cup cur.arch)
       THEN [p EXCEPT !.open = IF p.pass \in opened1 THEN opened1 \ {p.pass} ELSE opened1,
                      !.arch = IF p.pass \in opened1 THEN archived1 \cup {p.pass} ELSE archived1,
                      !.turn = IF p.pass \in opened1 THEN p.turn \ {p.pass} ELSE p.turn,
                      !.queued = [j \in Ids |-> IF j \in G THEN p.dropped[j] ELSE p.queued[j]],
                      !.gave = [j \in Ids |-> IF j \in G THEN p.dropped[j] ELSE p.gave[j]],
                      !.kept = [j \in Ids |-> IF j \in G THEN 0 ELSE p.queued[j]],
                      !.phase = "failed"]
       ELSE cur

\* The crash came once everything was archived: the next start resumes
\* the pass, as Restart then Resume do.
CutResume(cur, r) ==
    LET N == r.new P == r.pass
        p0 == [cur EXCEPT !.phase = "merging",
                          !.src = cur.open,
                          !.dropped = cur.queued,
                          !.owed = cur.queued,
                          !.turn = (cur.turn \cup cur.open) \ cur.open,
                          !.gave = Zero,
                          !.kept = Zero,
                          !.after = Zero,
                          !.new = N,
                          !.open = (cur.open \cup {N}) \ cur.open,
                          !.arch = cur.arch \cup cur.open,
                          !.stopped = cur.stopped \cup cur.open,
                          !.queued = [j \in Ids |-> IF j \in cur.open THEN 0 ELSE cur.queued[j]],
                          !.fresh = cur.fresh \cup {N}]
        p == [p0 EXCEPT !.lives = p0.lives + 1, !.crashes = p0.crashes + 1]
    IN IF /\ cur.phase = "none"
          /\ cur.new = NoId
          /\ cur.pass = NoId
          /\ N \in Ids /\ N \notin (cur.open \cup cur.arch)
          /\ P \in Ids /\ P \notin (p.open \cup p.arch)
          /\ cur.open \cap cur.stopped = {}
       THEN [p EXCEPT !.phase = "summarizing",
                      !.pass = P,
                      !.open = p.open \cup {P},
                      !.turn = p.turn \cup {P},
                      !.answered = FALSE,
                      !.passruns = p.passruns + 1]
       ELSE cur

\* The crash came once the pass was sent: the merge stands as taken, and
\* the restart only starts another life.
CutDone(cur, r) ==
    [MergeFull(cur, r) EXCEPT !.lives = MergeFull(cur, r).lives + 1,
                               !.crashes = MergeFull(cur, r).crashes + 1]

After(r, cur) ==
    CASE r.op = "send" -> {Send(cur, r)}
      [] r.op = "hold" -> {Hold(cur, r)}
      [] r.op = "merge" -> {MergeFull(cur, r)}
      [] r.op = "loadback" -> {TraceLoadBack(cur, r)}
      [] r.op = "answer" -> {TraceAnswer(cur, r)}
      [] r.op = "clear" -> {TraceClear(cur, r)}
      [] r.op = "losenew" -> {LoseNewRestart(cur, r)}
      [] r.op = "restart" -> {RestartOnly(cur, r)}
      [] r.op = "cutresume" -> {CutResume(cur, r)}
      [] r.op = "cutdone" -> {CutDone(cur, r)}
      [] r.op = "cutfail" -> {CutFailFull(cur, r), RestartOnly(cur, r)}
      [] r.op = "tick" -> {cur}
      [] OTHER -> {cur}

Holds(x, r) ==
    /\ x.phase = r.phase /\ x.open = r.open /\ x.arch = r.arch /\ x.src = r.src
    /\ x.new = r.new /\ x.pass = r.pass /\ x.turn = r.turn /\ x.stopped = r.stopped
    /\ x.dropped = r.dropped /\ x.queued = r.queued /\ x.held = r.held
    /\ x.opened = r.opened /\ x.answered = r.opened
    /\ x.back = r.back /\ x.fresh = r.fresh /\ x.lives = r.lives
    /\ x.passruns = r.passruns /\ x.crashes = r.crashes

\* The first record is the engine as it opened.
TraceInit == Init /\ Holds(mkState, Trace[1]) /\ i = 2
TraceNext ==
    \/ /\ i <= Len(Trace)
       /\ \E t \in After(Trace[i], mkState) : FromRec(t) /\ Holds(t, Trace[i]) /\ i' = i + 1
    \/ i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext]_traceVars

TraceTypeOK == TypeOK
TraceTurnStopped == TurnStopped
TraceSourcesArchived == SourcesArchived
TraceFailedGivesBack == FailedGivesBack
TraceNoDoubleQueue == NoDoubleQueue
TraceNoTurnBeforeOpening == NoTurnBeforeOpening
TraceHeldDelivered == HeldDelivered
TraceOnePass == OnePass
=============================================================================
