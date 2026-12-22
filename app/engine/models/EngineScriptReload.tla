------------------------- MODULE EngineScriptReload -------------------------
\* Model of app/engine/script_reload.{h,cpp} (ScriptReloader) over the two halves of a game-tree reload in
\* app/starlark/starlark.cpp (StarlarkHost::prepare_game_tree_reload, StarlarkHost::publish_prepared) and its
\* stat-only look (StarlarkHost::game_tree_needs_reload).
\*
\* The loop asks (Request, Poke). A compile runs as one job off the loop (WorkerRun reads and compiles the
\* tree; it changes nothing a reader sees). The loop installs it in one step when it drains the job (Deliver).
\* Meanwhile the bundle in force serves every call. Proven here:
\*   OneCompileAtATime  at most one compile job exists.
\*   AnswerSawItsTree   a request is answered only by a look at the tree that began after the request.
\*   InForceCompiled    the bundle in force is always one that compiled: a failed compile changes nothing
\*                      but the error recorded.
\*   InstallOnItsBase   a compile is installed only on the host state it was prepared against; one that
\*                      another load overtook (SyncReload) is thrown away and the tree looked at again.
\*   RefusedTreeSaidOnce  between two edits a refused tree is compiled, and its error recorded, at most once.
\*
\* Versions are the tree's contents; Bad are those that do not compile. Edits may restore an earlier content
\* (a touch is an edit to the same content). Stamps are the files' metadata: any edit changes them.
EXTENDS Integers, FiniteSets

CONSTANTS Versions, Bad, MaxEdits, MaxRequests, MaxLoads, Fault

None == -1
Aborted == -2
Unanswered == -3
Requests == 1..MaxRequests
Outcomes == {"none", "unchanged", "rejected", "compiled", "failed"}

VARIABLES
    tree,            \* the tree's content on disk
    edits,           \* edits so far (the tree's epoch)
    inForce,         \* the content of the bundle in force
    gen,             \* the host's live generation
    seq,             \* the host's reload count (StarlarkHost::reload_seq_)
    refused,         \* the content last refused (rejected_game_tree_), or None
    errorOf,         \* the content whose error is recorded (last_error), or None
    loadedStampOk,   \* last_loaded_stat_stamp_ is the tree's stamp now
    refusedStampOk,  \* rejected_game_tree_->stat_stamp is the tree's stamp now
    said,            \* errors recorded by a compile since the last edit
    phase,           \* "idle" | "compiling"
    jobs,            \* compile jobs in existence (0 or 1)
    jobRan,          \* the running job has prepared its result
    jobRead,         \* the content it read
    jobEpoch,        \* edits when it read
    jobBase,         \* seq when it read
    jobOutcome,      \* what publishing it would do
    again,           \* a request came while it ran: look again after it
    waitCur,         \* requests answered when the running compile is installed
    waitNext,        \* requests answered after the next look
    nextReq,
    reqEpoch,        \* edits when each request came
    answerSaw,       \* the epoch of the look that answered it (Aborted: the job did not run to its end)
    installBaseOk,   \* every install so far was on the state it was prepared against
    loads            \* SyncReloads so far

vars == <<tree, edits, inForce, gen, seq, refused, errorOf, loadedStampOk, refusedStampOk, said,
          phase, jobs, jobRan, jobRead, jobEpoch, jobBase, jobOutcome, again, waitCur, waitNext,
          nextReq, reqEpoch, answerSaw, installBaseOk, loads>>
hostVars == <<inForce, gen, seq, refused, errorOf, loadedStampOk, refusedStampOk, said>>
jobVars == <<jobRan, jobRead, jobEpoch, jobBase, jobOutcome>>

\* The tree at boot: content 0, which compiles (ASSUME below).
Boot == 0
ASSUME Boot \in Versions /\ Boot \notin Bad

Init ==
    /\ tree = Boot
    /\ edits = 0
    /\ inForce = Boot
    /\ gen = 1
    /\ seq = 1
    /\ refused = None
    /\ errorOf = None
    /\ loadedStampOk = TRUE
    /\ refusedStampOk = FALSE
    /\ said = 0
    /\ phase = "idle"
    /\ jobs = 0
    /\ jobRan = FALSE
    /\ jobRead = None
    /\ jobEpoch = 0
    /\ jobBase = 0
    /\ jobOutcome = "none"
    /\ again = FALSE
    /\ waitCur = {}
    /\ waitNext = {}
    /\ nextReq = 0
    /\ reqEpoch = [r \in Requests |-> 0]
    /\ answerSaw = [r \in Requests |-> Unanswered]
    /\ installBaseOk = TRUE
    /\ loads = 0

\* StarlarkHost::game_tree_needs_reload (stats only).
NeedsReload ==
    IF loadedStampOk THEN errorOf # None
    ELSE IF refusedStampOk THEN errorOf # refused
    ELSE TRUE

\* StarlarkHost::prepare_game_tree_locked: what publishing would do.
PrepareOutcome ==
    IF loadedStampOk THEN "unchanged"
    ELSE IF refusedStampOk /\ Fault # "recompile_refused" THEN "rejected"
    ELSE IF tree = inForce THEN "unchanged"
    ELSE IF tree = refused /\ Fault # "recompile_refused" THEN "rejected"
    ELSE IF tree \in Bad THEN "failed"
    ELSE "compiled"

\* StarlarkHost::publish_prepared_locked once its staleness check has passed: content read at epoch `ep`.
Publish(outcome, content, ep) ==
    /\ seq' = seq + 1
    /\ CASE outcome = "unchanged" ->
              /\ errorOf' = None
              /\ loadedStampOk' = (loadedStampOk \/ edits = ep)
              /\ UNCHANGED <<inForce, gen, refused, refusedStampOk, said>>
         [] outcome = "rejected" ->
              /\ errorOf' = refused
              /\ refusedStampOk' = (refusedStampOk \/ edits = ep)
              /\ UNCHANGED <<inForce, gen, refused, loadedStampOk, said>>
         [] outcome = "compiled" \/ (outcome = "failed" /\ Fault = "install_failed") ->
              /\ inForce' = content
              /\ gen' = gen + 1
              /\ errorOf' = None
              /\ refused' = None
              /\ refusedStampOk' = FALSE
              /\ loadedStampOk' = (edits = ep)
              /\ UNCHANGED said
         [] outcome = "failed" /\ Fault # "install_failed" ->
              /\ errorOf' = content
              /\ refused' = content
              /\ refusedStampOk' = (edits = ep)
              /\ said' = said + 1
              /\ UNCHANGED <<inForce, gen, loadedStampOk>>

StartJob ==
    /\ phase' = "compiling"
    /\ jobs' = jobs + 1
    /\ jobRan' = FALSE
    /\ jobRead' = None
    /\ jobOutcome' = "none"
    /\ UNCHANGED <<jobEpoch, jobBase>>

\* Any content, including the one there now (a touch). The edit changes the files' stamps.
Edit(v) ==
    /\ edits < MaxEdits
    /\ tree' = v
    /\ edits' = edits + 1
    /\ loadedStampOk' = FALSE
    /\ refusedStampOk' = FALSE
    /\ said' = 0
    /\ UNCHANGED <<inForce, gen, seq, refused, errorOf, phase, jobs, jobVars, again, waitCur, waitNext,
                   nextReq, reqEpoch, answerSaw, installBaseOk, loads>>

\* ScriptReloader::request with an answer.
Request ==
    LET r == nextReq + 1 IN
    /\ nextReq < MaxRequests
    /\ nextReq' = r
    /\ reqEpoch' = [reqEpoch EXCEPT ![r] = edits]
    /\ IF phase = "compiling"
       THEN IF Fault = "join_running"
            THEN /\ waitCur' = waitCur \cup {r}
                 /\ UNCHANGED <<again, waitNext, phase, jobs, jobVars, answerSaw>>
            ELSE IF Fault = "two_compiles"
            THEN /\ waitCur' = waitCur \cup {r}
                 /\ jobs' = jobs + 1
                 /\ UNCHANGED <<again, waitNext, phase, jobVars, answerSaw>>
            ELSE /\ again' = TRUE
                 /\ waitNext' = waitNext \cup {r}
                 /\ UNCHANGED <<waitCur, phase, jobs, jobVars, answerSaw>>
       ELSE IF NeedsReload
            THEN /\ StartJob
                 /\ waitCur' = {r}
                 /\ UNCHANGED <<again, waitNext, answerSaw>>
            ELSE /\ answerSaw' = [answerSaw EXCEPT ![r] = edits]
                 /\ UNCHANGED <<again, waitCur, waitNext, phase, jobs, jobVars>>
    /\ UNCHANGED <<tree, edits, hostVars, installBaseOk, loads>>

\* ScriptReloader::request with no answer (a frame, the theme host).
Poke ==
    /\ IF phase = "compiling"
       THEN /\ again' = TRUE
            /\ UNCHANGED <<phase, jobs, jobVars>>
       ELSE IF NeedsReload
            THEN /\ StartJob
                 /\ UNCHANGED again
            ELSE UNCHANGED <<again, phase, jobs, jobVars>>
    /\ UNCHANGED <<tree, edits, hostVars, waitCur, waitNext, nextReq, reqEpoch, answerSaw, installBaseOk, loads>>

\* The job's work, off the loop: StarlarkHost::prepare_game_tree_reload. It changes nothing a reader sees.
WorkerRun ==
    /\ phase = "compiling"
    /\ ~jobRan
    /\ jobRan' = TRUE
    /\ jobRead' = tree
    /\ jobEpoch' = edits
    /\ jobBase' = seq
    /\ jobOutcome' = PrepareOutcome
    /\ UNCHANGED <<tree, edits, hostVars, phase, jobs, again, waitCur, waitNext, nextReq, reqEpoch, answerSaw,
                   installBaseOk, loads>>

\* After a job ends: look again when asked to; answer the requests the look needs no compile for.
AfterJob(pendingNext, look) ==
    IF look /\ (NeedsReload')
    THEN /\ phase' = "compiling"
         /\ jobs' = 1
         /\ jobRan' = FALSE
         /\ jobRead' = None
         /\ jobOutcome' = "none"
         /\ waitCur' = pendingNext
         /\ waitNext' = {}
    ELSE /\ phase' = "idle"
         /\ jobs' = 0
         /\ jobRan' = FALSE
         /\ jobRead' = None
         /\ jobOutcome' = "none"
         /\ waitCur' = {}
         /\ waitNext' = {}

\* The loop drains the job's completion: ScriptReloader::finished with the prepared result.
Deliver ==
    /\ phase = "compiling"
    /\ jobRan
    /\ jobs = 1
    /\ LET stale == jobBase # seq /\ Fault # "install_stale" IN
       IF stale
       THEN /\ UNCHANGED hostVars
            /\ UNCHANGED installBaseOk
            /\ AfterJob(waitCur \cup waitNext, TRUE)
            /\ answerSaw' = [r \in Requests |->
                                IF r \in waitNext \cup waitCur /\ ~(NeedsReload') THEN edits
                                ELSE answerSaw[r]]
       ELSE /\ Publish(jobOutcome, jobRead, jobEpoch)
            /\ installBaseOk' = (installBaseOk /\ (jobOutcome # "compiled" \/ jobBase = seq))
            /\ AfterJob(waitNext, again)
            /\ answerSaw' = [r \in Requests |->
                                IF r \in waitCur THEN jobEpoch
                                ELSE IF r \in waitNext /\ ~(again /\ NeedsReload') THEN edits
                                ELSE answerSaw[r]]
    /\ again' = FALSE
    /\ UNCHANGED <<tree, edits, jobEpoch, jobBase, nextReq, reqEpoch, loads>>

\* The job ended without its result (cancelled, or its work threw): nothing changed.
JobFails ==
    /\ phase = "compiling"
    /\ jobs = 1
    /\ UNCHANGED hostVars
    /\ AfterJob(waitNext, again)
    /\ answerSaw' = [r \in Requests |->
                        IF r \in waitCur THEN Aborted
                        ELSE IF r \in waitNext /\ ~(again /\ NeedsReload) THEN edits
                        ELSE answerSaw[r]]
    /\ again' = FALSE
    /\ UNCHANGED <<tree, edits, jobEpoch, jobBase, nextReq, reqEpoch, installBaseOk, loads>>

\* Another thread's synchronous reload (StarlarkHost::reload_game_tree_if_changed): prepare and publish in one
\* step under the host's lock. Never inside WorkerRun, which holds that lock.
SyncReload ==
    /\ loads < MaxLoads
    /\ loads' = loads + 1
    /\ Publish(PrepareOutcome, tree, edits)
    /\ UNCHANGED <<tree, edits, phase, jobs, jobVars, again, waitCur, waitNext, nextReq, reqEpoch, answerSaw,
                   installBaseOk>>

Next ==
    \/ \E v \in Versions : Edit(v)
    \/ Request
    \/ Poke
    \/ WorkerRun
    \/ Deliver
    \/ JobFails
    \/ SyncReload

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ tree \in Versions
    /\ inForce \in Versions
    /\ refused \in Versions \cup {None}
    /\ errorOf \in Versions \cup {None}
    /\ phase \in {"idle", "compiling"}
    /\ jobOutcome \in Outcomes
    /\ waitCur \subseteq Requests
    /\ waitNext \subseteq Requests
    /\ (phase = "idle") => (waitCur = {} /\ waitNext = {} /\ ~again /\ jobs = 0)

OneCompileAtATime == jobs <= 1

AnswerSawItsTree ==
    \A r \in Requests : answerSaw[r] >= 0 => answerSaw[r] >= reqEpoch[r]

InForceCompiled == inForce \notin Bad

InstallOnItsBase == installBaseOk

RefusedTreeSaidOnce == said <= 1

\* Every request made is either answered or waiting.
NoLostRequest ==
    \A r \in 1..nextReq : answerSaw[r] # Unanswered \/ r \in waitCur \/ r \in waitNext
=============================================================================
