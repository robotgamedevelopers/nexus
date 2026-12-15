----------------------------- MODULE AppStarlark -----------------------------
(***************************************************************************)
(* Formal model of Engine Layer A13 (app/starlark: StarlarkHost) and its   *)
(* S1 reload/capability/bounds/non-bricking invariants:                    *)
(*   1. OnlyTestedLive:    no bundle goes live unless its test_* passed    *)
(*   2. LastGoodPreserved: failed compile or failed test_* keeps last_good *)
(*   3. EvalBounded:       step budget aborts unbounded loops at MaxSteps  *)
(*   4. NoRawSecret:       vault capability yields opaque SecretRef only   *)
(*   5. BundleAtomic:      readers never observe a torn multi-module swap  *)
(*   6. ServerNeverBricks: broken startup/edit keeps host usable (engine-  *)
(*      level open()/handle_rpc() tested in engine_starlark_reload_test)   *)
(*   7. ErrorSurfaced:     failed reload surfaces error; good reload clears*)
(*                                                                         *)
(* Mode "good" models the implementation. Reversed witnesses (witnesses/): *)
(*   "activateuntested"  activates a bundle without passing RunSelfTests   *)
(*   "droplastgood"      drops live bundle when reload compile/test fails  *)
(*   "unboundedloop"     continues stepping looping eval past MaxSteps     *)
(*   "rawsecret"         exposes raw secret bytes to Starlark              *)
(*   "tornbundle"        updates modules one-by-one so readers see a mix   *)
(*   "brickonbroken"     bricks server on broken startup or broken reload  *)
(*   "swallowerror"      drops error diagnostic on failed compile/test     *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    Bundles,
    Readers,
    Modules,
    Secrets,
    MaxSteps,
    MaxGen,
    Mode

ASSUME Mode \in {"good", "activateuntested", "droplastgood", "unboundedloop",
                 "rawsecret", "tornbundle", "brickonbroken", "swallowerror"}

VARIABLES
    live,
    generation,
    hasLive,
    candidate,
    candPartial,
    stage,
    testedOk,
    readerView,
    evalState,
    evalSteps,
    evalLooping,
    exposedSecret,
    lastReloadFailed,
    hasError,
    serverAlive

vars == <<live, generation, hasLive, candidate, candPartial, stage, testedOk,
          readerView, evalState, evalSteps, evalLooping, exposedSecret,
          lastReloadFailed, hasError, serverAlive>>

MaxBundle == MaxGen + 1
ZeroBundle == [m \in Modules |-> 0]

Init ==
    /\ live = ZeroBundle
    /\ generation = 0
    /\ hasLive = FALSE
    /\ candidate = 0
    /\ candPartial = {}
    /\ stage = "idle"
    /\ testedOk = {}
    /\ readerView = [r \in Readers |-> ZeroBundle]
    /\ evalState = "idle"
    /\ evalSteps = 0
    /\ evalLooping = FALSE
    /\ exposedSecret = "none"
    /\ lastReloadFailed = FALSE
    /\ hasError = FALSE
    /\ serverAlive = TRUE

\* Parse + freeze a candidate bundle b not currently live.
BeginReload(b) ==
    /\ stage = "idle"
    /\ generation < MaxGen
    /\ b \in Bundles
    /\ \A m \in Modules : live[m] # b
    /\ candidate' = b
    /\ candPartial' = {}
    /\ stage' = "compiled"
    /\ testedOk' = testedOk \ {b}
    /\ UNCHANGED <<live, generation, hasLive, readerView, evalState, evalSteps,
                   evalLooping, exposedSecret, lastReloadFailed, hasError, serverAlive>>

\* Syntax/freeze failure on startup or live edit. Good keeps last_good, stays alive, and surfaces error.
FailSyntax(b) ==
    /\ stage = "idle"
    /\ generation < MaxGen
    /\ b \in Bundles
    /\ \A m \in Modules : live[m] # b
    /\ live' = IF Mode = "droplastgood" THEN ZeroBundle ELSE live
    /\ lastReloadFailed' = TRUE
    /\ hasError' = IF Mode = "swallowerror" THEN FALSE ELSE TRUE
    /\ serverAlive' = IF Mode = "brickonbroken" THEN FALSE ELSE serverAlive
    /\ UNCHANGED <<generation, hasLive, candidate, candPartial, stage, testedOk,
                   readerView, evalState, evalSteps, evalLooping, exposedSecret>>

\* Run every test_*() function in an isolated dry-run sandbox on the compiled candidate.
RunSelfTests(pass) ==
    /\ stage = "compiled"
    /\ pass \in BOOLEAN
    /\ stage' = IF pass THEN "tested_ok" ELSE "tested_bad"
    /\ testedOk' = IF pass THEN testedOk \cup {candidate} ELSE testedOk \ {candidate}
    /\ UNCHANGED <<live, generation, hasLive, candidate, candPartial,
                   readerView, evalState, evalSteps, evalLooping, exposedSecret,
                   lastReloadFailed, hasError, serverAlive>>

\* Atomic activation of a validated bundle (clears error state on activation).
Activate ==
    /\ IF Mode = "activateuntested"
         THEN stage \in {"compiled", "tested_ok", "tested_bad"}
         ELSE stage = "tested_ok"
    /\ IF Mode = "tornbundle"
         THEN /\ stage' = "activating"
              /\ candPartial' = {}
              /\ UNCHANGED <<live, generation, hasLive, candidate, lastReloadFailed, hasError, serverAlive>>
         ELSE /\ live' = [m \in Modules |-> candidate]
              /\ generation' = generation + 1
              /\ hasLive' = TRUE
              /\ candidate' = 0
              /\ candPartial' = {}
              /\ stage' = "idle"
              /\ lastReloadFailed' = FALSE
              /\ hasError' = FALSE
              /\ UNCHANGED <<serverAlive>>
    /\ UNCHANGED <<testedOk, readerView, evalState, evalSteps, evalLooping, exposedSecret>>

\* Torn-bundle defect only: non-atomic per-module update while readers can sample mid-swap.
ActivateModule(m) ==
    /\ Mode = "tornbundle"
    /\ stage = "activating"
    /\ m \in Modules \ candPartial
    /\ live' = [live EXCEPT ![m] = candidate]
    /\ candPartial' = candPartial \cup {m}
    /\ IF candPartial' = Modules
         THEN /\ generation' = generation + 1
              /\ hasLive' = TRUE
              /\ candidate' = 0
              /\ stage' = "idle"
              /\ lastReloadFailed' = FALSE
              /\ hasError' = FALSE
         ELSE UNCHANGED <<generation, hasLive, candidate, stage, lastReloadFailed, hasError>>
    /\ UNCHANGED <<testedOk, readerView, evalState, evalSteps, evalLooping, exposedSecret, serverAlive>>

\* Abort a failed or cancelled reload. Good leaves live intact, stays alive, and surfaces error on tested_bad.
AbortReload ==
    /\ stage \in {"compiled", "tested_bad"}
    /\ live' = IF Mode = "droplastgood" /\ stage = "tested_bad" THEN ZeroBundle ELSE live
    /\ candidate' = 0
    /\ candPartial' = {}
    /\ stage' = "idle"
    /\ IF stage = "tested_bad"
         THEN /\ lastReloadFailed' = TRUE
              /\ hasError' = IF Mode = "swallowerror" THEN FALSE ELSE TRUE
              /\ serverAlive' = IF Mode = "brickonbroken" THEN FALSE ELSE serverAlive
         ELSE UNCHANGED <<lastReloadFailed, hasError, serverAlive>>
    /\ UNCHANGED <<generation, hasLive, testedOk, readerView, evalState, evalSteps, evalLooping, exposedSecret>>

\* A concurrent reader thread snapshots the currently active bundle.
ReaderSample(r) ==
    /\ r \in Readers
    /\ readerView' = [readerView EXCEPT ![r] = live]
    /\ UNCHANGED <<live, generation, hasLive, candidate, candPartial, stage, testedOk,
                   evalState, evalSteps, evalLooping, exposedSecret,
                   lastReloadFailed, hasError, serverAlive>>

\* Start evaluating a Starlark entrypoint on the active bundle.
StartEval(looping) ==
    /\ evalState # "running"
    /\ \A m \in Modules : live[m] # 0
    /\ looping \in BOOLEAN
    /\ evalState' = "running"
    /\ evalSteps' = 0
    /\ evalLooping' = looping
    /\ UNCHANGED <<live, generation, hasLive, candidate, candPartial, stage, testedOk,
                   readerView, exposedSecret, lastReloadFailed, hasError, serverAlive>>

\* Advance one evaluation statement, honoring MaxSteps (unless Mode = "unboundedloop").
StepEval ==
    /\ evalState = "running"
    /\ IF ~evalLooping
         THEN /\ evalSteps < MaxSteps
              /\ evalSteps' = evalSteps + 1
              /\ evalState' \in {"running", "done"}
              /\ (evalSteps' = MaxSteps => evalState' = "done")
         ELSE IF evalSteps < MaxSteps
                THEN /\ evalSteps' = evalSteps + 1
                     /\ evalState' = "running"
                ELSE IF Mode = "unboundedloop" /\ evalSteps <= MaxSteps
                       THEN /\ evalSteps' = evalSteps + 1
                            /\ evalState' = "running"
                       ELSE /\ evalState' = "aborted"
                            /\ UNCHANGED evalSteps
    /\ UNCHANGED <<live, generation, hasLive, candidate, candPartial, stage, testedOk,
                   readerView, evalLooping, exposedSecret,
                   lastReloadFailed, hasError, serverAlive>>

\* Starlark invokes vault capability to request a secret.
RequestSecret(s) ==
    /\ s \in Secrets
    /\ \A m \in Modules : live[m] # 0
    /\ exposedSecret' = IF Mode = "rawsecret" THEN "raw" ELSE "ref"
    /\ UNCHANGED <<live, generation, hasLive, candidate, candPartial, stage, testedOk,
                   readerView, evalState, evalSteps, evalLooping,
                   lastReloadFailed, hasError, serverAlive>>

Next ==
    \/ \E b \in Bundles : BeginReload(b) \/ FailSyntax(b)
    \/ \E pass \in BOOLEAN : RunSelfTests(pass)
    \/ Activate
    \/ \E m \in Modules : ActivateModule(m)
    \/ AbortReload
    \/ \E r \in Readers : ReaderSample(r)
    \/ \E looping \in BOOLEAN : StartEval(looping)
    \/ StepEval
    \/ \E s \in Secrets : RequestSecret(s)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ live \in [Modules -> ({0} \cup Bundles)]
    /\ generation \in 0..MaxGen
    /\ hasLive \in BOOLEAN
    /\ candidate \in ({0} \cup Bundles)
    /\ candPartial \subseteq Modules
    /\ stage \in {"idle", "compiled", "tested_ok", "tested_bad", "activating"}
    /\ testedOk \subseteq Bundles
    /\ readerView \in [Readers -> [Modules -> ({0} \cup Bundles)]]
    /\ evalState \in {"idle", "running", "done", "aborted"}
    /\ evalSteps \in 0..(MaxSteps + 1)
    /\ evalLooping \in BOOLEAN
    /\ exposedSecret \in {"none", "ref", "raw"}
    /\ lastReloadFailed \in BOOLEAN
    /\ hasError \in BOOLEAN
    /\ serverAlive \in BOOLEAN

OnlyTestedLive == \A m \in Modules : live[m] # 0 => live[m] \in testedOk

LastGoodPreserved == hasLive => (\A m \in Modules : live[m] # 0)

EvalBounded == evalSteps <= MaxSteps

NoRawSecret == exposedSecret # "raw"

BundleAtomic ==
    /\ \A m1, m2 \in Modules : live[m1] = live[m2]
    /\ \A r \in Readers : \A m1, m2 \in Modules : readerView[r][m1] = readerView[r][m2]

ServerNeverBricks == serverAlive = TRUE

ErrorSurfaced == lastReloadFailed <=> hasError
=============================================================================
