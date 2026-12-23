---------------------------- MODULE VendorUpdate ----------------------------
(***************************************************************************)
(* Keeping each vendor's command-line program (Claude Code, Codex, Grok,   *)
(* Antigravity, Muse) up to date, as v1.0.80 does (models/HarnessUpdate.tla *)
(* and src/server/harness_update.h on main, read as the specification; in  *)
(* v2 app/drivers/vendor_update.h, bound to this model by                  *)
(* app/drivers/tests/vendor_update_walk.cpp through VendorUpdateTrace.tla).*)
(* One harness: the server's book of it (its phase, whether its version    *)
(* was read, the newest a check found, when it last checked, the versions  *)
(* it refused, the hold after a refusal, the version a too-old start was   *)
(* checked for, the last step's outcome) and the step run at a safe moment *)
(* (install, the canary, the way back), with the AIs on the harness        *)
(* starting and ending turns.                                              *)
(*                                                                         *)
(* The cycle the person sees is State: unknown (its version not yet read), *)
(* checking, current, available (a newer version waits for a safe moment), *)
(* applying, applied, failed.                                              *)
(*                                                                         *)
(* v1's model, with three additions, each a thing v1's code does that its  *)
(* model left out:                                                         *)
(* - the first step reads the version installed (FirstLook); until then   *)
(*   nothing is checked or installed;                                      *)
(* - an install may leave the program answering no version at all (the     *)
(*   updater deleted the version before and left a broken link): the       *)
(*   canary sends it back like a version that stops an AI, and it is never *)
(*   a refused version (installed = 0 here is "no version");               *)
(* - the server may stop in the middle of a step (Crash: keeping the copy, *)
(*   installing, or on the way back): the book read                        *)
(*   back says "interrupted", and at the next safe moment the version      *)
(*   before goes back (ResumeBegin, Recover). Meanwhile a start runs the   *)
(*   version before (the copy kept of it). v1 lifts the pin at a restart,  *)
(*   so a start between the restart and the recovery runs the version     *)
(*   under trial: the fault crashpin is v1's behaviour, and is refused.    *)
(*                                                                         *)
(* Not modelled: the way back's own failure (a rename refused: the log     *)
(* says so loudly and how to update by hand), a stop during a check or     *)
(* while waiting (the book read back is idle; nothing was installed), the  *)
(* person changing the version by hand (it only lifts a hold).             *)
(*                                                                         *)
(* Fault names a planted bug for a reversed witness ("none" for the spec): *)
(*   busy      the update begins with a turn open (applied under a turn)   *)
(*   keep      the canary's verdict is ignored: a version that stops an AI *)
(*             is kept                                                     *)
(*   noback    an install that left no working version is not gone back   *)
(*             from (a failed update that leaves no working version)       *)
(*   retry     a refusal is not remembered: the broken version is found    *)
(*             and installed again at every check                          *)
(*   rate      a check runs whenever the book is idle, not once per        *)
(*             interval                                                    *)
(*   nopin     a start during the update runs the version being tried      *)
(*   crashpin  after a stop mid-update, a start runs what is installed     *)
(*             (v1.0.80's behaviour)                                       *)
(*   ceiling   a check takes a version past the declared ceiling           *)
(*   inplacebusy  an in-place install (Antigravity) begun while a turn     *)
(*             runs, as if it were installed beside: its file is replaced  *)
(*             under the turn                                              *)
(*   norestore an install beside that removed the version before is not    *)
(*             put back from the copy before the canary: a running turn's  *)
(*             file is gone                                                *)
(*                                                                         *)
(* v2's one change of v1's rule (2026-12-22, a fleet never idle waited     *)
(* hours): a harness updated beside its old version (Beside: Claude Code,  *)
(* Codex, Grok) begins while turns run; their files are left as they are   *)
(* (TurnsKeepTheirFile), new starts stay on the version before until the   *)
(* canary passes. One updated in place begins only with no turn open, and  *)
(* its starts are held while it installs.                                  *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS MaxVersion,   \* versions 1..MaxVersion; the vendor publishes them in order
          Initial,      \* the version installed at the start
          Breaks,       \* the versions that stop an AI that was ready (the canary's verdict)
          Ceiling,      \* the newest version the harness's driver declares it works with; 0: none declared
          Interval,     \* the policy's interval between checks, in ticks; 0: never on a timer
          MaxTime,      \* the last tick
          AIs,          \* the AIs on the harness
          CanCheck,     \* the harness says its newest version without installing
          PersonPin,    \* the person pinned the harness to the version it has
          MaxCrashes,   \* how many times the server may stop in the middle of a step
          Beside,       \* its updater writes the new version beside the old one and switches a link (Claude, Codex,
                        \* Grok); FALSE: it replaces the file in place (Antigravity)
          Fault

ASSUME Fault \in {"none", "busy", "keep", "noback", "retry", "rate", "nopin", "crashpin", "ceiling", "inplacebusy",
                  "norestore"}
ASSUME Initial \in 1..MaxVersion /\ Initial \notin Breaks /\ Breaks \subseteq 1..MaxVersion

Versions == 1..MaxVersion
NoVersion == 0
Phases == {"idle", "checking", "waiting", "updating", "canary", "interrupted", "recovering"}
Outcomes == {"none", "applied", "back", "failed", "same"}
States == {"unknown", "checking", "current", "available", "applying", "applied", "failed"}

VARIABLES now,        \* the clock
          latest,     \* the newest version the vendor publishes
          installed,  \* the version the harness's program answers (0: it answers none)
          known,      \* the book has read the version installed
          phase,
          target,     \* the newest version a check found and nexus may install (0: none)
          lastCheck,  \* when the last check on the timer ran (meaningless while never)
          never,      \* no check has run on the timer
          refused,    \* the versions the canary refused
          held,       \* a harness that cannot check: the version it went back to after a refusal (0: not held)
          tooOld,     \* an AI's start was refused for a version too old, not yet checked for
          tooOldSeen, \* the version a too-old start was last checked for (0: none)
          keep,       \* during a step: the version before it, which starts use and the way back goes to
          outcome,    \* how the last update step ended, until the next check's answer
          crashes,    \* how many times the server stopped mid-step
          turns,      \* each AI's open turn, by the version it runs (0: none)
          installs,   \* history: how many times each version was installed
          cut,        \* history: an update began with a turn open
          early,      \* history: a check ran that was not due
          onDisk      \* the versions whose program file is on disk (a kept copy is not one)

vars == <<now, latest, installed, known, phase, target, lastCheck, never, refused, held, tooOld, tooOldSeen, keep,
          outcome, crashes, turns, installs, cut, early, onDisk>>

Init == /\ now = 0
        /\ latest = Initial
        /\ installed = Initial
        /\ known = FALSE
        /\ phase = "idle"
        /\ target = 0
        /\ lastCheck = 0
        /\ never = TRUE
        /\ refused = {}
        /\ held = 0
        /\ tooOld = FALSE
        /\ tooOldSeen = 0
        /\ keep = 0
        /\ outcome = "none"
        /\ crashes = 0
        /\ turns = [a \in AIs |-> 0]
        /\ installs = [v \in Versions |-> 0]
        /\ cut = FALSE
        /\ early = FALSE
        /\ onDisk = {Initial}

Updating == phase \in {"updating", "canary", "interrupted", "recovering"}

\* The version a start runs: during a step (and after a stop in the middle of one), the one before it (pinned);
\* otherwise the one installed.
Pinned == \/ phase \in {"updating", "canary"} /\ Fault # "nopin"
          \/ phase \in {"interrupted", "recovering"} /\ Fault # "crashpin"
Program == IF Pinned THEN keep ELSE installed

Quiet == \A a \in AIs : turns[a] = 0

DueTimer == Interval > 0 /\ (never \/ now >= lastCheck + Interval)
DueOld == tooOld /\ tooOldSeen # installed

\* What the person sees of the cycle.
State == IF ~known THEN "unknown"
         ELSE CASE phase = "checking" -> "checking"
                [] phase = "waiting" -> "available"
                [] Updating -> "applying"
                [] outcome = "applied" -> "applied"
                [] outcome \in {"back", "failed"} -> "failed"
                [] OTHER -> "current"

\* ---- the world ----

Tick == /\ now < MaxTime
        /\ now' = now + 1
        /\ UNCHANGED <<onDisk, latest, installed, known, phase, target, lastCheck, never, refused, held, tooOld, tooOldSeen,
                       keep, outcome, crashes, turns, installs, cut, early>>

Publish == /\ latest < MaxVersion
           /\ latest' = latest + 1
           /\ UNCHANGED <<onDisk, now, installed, known, phase, target, lastCheck, never, refused, held, tooOld, tooOldSeen,
                          keep, outcome, crashes, turns, installs, cut, early>>

\* An AI's start is refused for a version too old (the Claude driver's floor; the server reads it off the readiness
\* check's reason).
RefusedOld == /\ ~tooOld
              /\ tooOld' = TRUE
              /\ UNCHANGED <<onDisk, now, latest, installed, known, phase, target, lastCheck, never, refused, held, tooOldSeen,
                             keep, outcome, crashes, turns, installs, cut, early>>

\* A start during an in-place install is held (its file is being replaced); one beside it runs the version before.
Start(a) == /\ turns[a] = 0
            /\ ~(phase \in {"updating", "canary"} /\ ~Beside)
            /\ turns' = [turns EXCEPT ![a] = Program]
            /\ UNCHANGED <<onDisk, now, latest, installed, known, phase, target, lastCheck, never, refused, held, tooOld,
                           tooOldSeen, keep, outcome, crashes, installs, cut, early>>

End(a) == /\ turns[a] # 0
          /\ turns' = [turns EXCEPT ![a] = 0]
          /\ UNCHANGED <<onDisk, now, latest, installed, known, phase, target, lastCheck, never, refused, held, tooOld,
                         tooOldSeen, keep, outcome, crashes, installs, cut, early>>

\* The server stops in the middle of a step: while the copy is kept or the updater runs ("updating": nothing changed
\* yet, or the updater changed it, which is "canary"), or on the way back (phase "canary": the link may already be
\* flipped back, so either version is installed). What it read back: the book says the step was interrupted, with
\* the version before; the target and a too-old start are not kept (they are found again).
Crash == /\ crashes < MaxCrashes
         /\ phase \in {"updating", "canary"}
         /\ phase' = "interrupted"
         /\ installed' \in IF phase = "canary" THEN {installed, keep} ELSE {installed}
         /\ onDisk' = IF installed' = keep THEN onDisk \cup {keep} ELSE onDisk
         /\ target' = 0
         /\ tooOld' = FALSE
         /\ crashes' = crashes + 1
         /\ UNCHANGED <<now, latest, known, lastCheck, never, refused, held, tooOldSeen, keep, outcome,
                        turns, installs, cut, early>>

\* ---- the book (Engine::next, checked, updated) and the steps (look, check, update, recover) ----

\* The first step on a harness: its version read from its program (no vendor is asked, no timer moves).
FirstLook == /\ ~known
             /\ known' = TRUE
             /\ UNCHANGED <<onDisk, now, latest, installed, phase, target, lastCheck, never, refused, held, tooOld, tooOldSeen,
                            keep, outcome, crashes, turns, installs, cut, early>>

\* Updated only by hand: held after a refusal, or a harness that cannot check under a declared ceiling.
ByHand == (held # 0 /\ held = installed) \/ (~CanCheck /\ Ceiling # 0)

\* A check is due: on the timer, or for a too-old start once per version installed. A harness that cannot check is
\* run only with no ceiling declared.
CheckWhen(asked) ==
         /\ known
         /\ phase = "idle"
         /\ ~PersonPin
         /\ asked \/ DueTimer \/ DueOld \/ Fault = "rate"
         /\ ~ByHand
         /\ phase' = IF CanCheck THEN "checking" ELSE "waiting"
         /\ early' = (early \/ ~(asked \/ DueTimer \/ DueOld))
         /\ IF asked \/ DueTimer \/ ~DueOld THEN lastCheck' = now /\ never' = FALSE
                                   ELSE UNCHANGED <<onDisk, lastCheck, never>>
         /\ tooOldSeen' = IF DueOld THEN installed ELSE tooOldSeen
         /\ tooOld' = FALSE
         /\ UNCHANGED <<onDisk, now, latest, installed, known, target, refused, held, keep, outcome, crashes, turns, installs,
                        cut>>

\* A harness updated by hand has its version read on the timer, nothing installed (a person's own update lifts a hold).
LookWhen(asked) ==
        /\ known
        /\ phase = "idle"
        /\ ~PersonPin
        /\ ByHand
        /\ (asked \/ DueTimer)
        /\ lastCheck' = now /\ never' = FALSE
        /\ UNCHANGED <<onDisk, now, latest, installed, known, phase, target, refused, held, tooOld, tooOldSeen, keep, outcome,
                       crashes, turns, installs, cut, early>>

Installable(v) == /\ v > installed
                  /\ v \notin refused \/ Fault = "retry"
                  /\ Ceiling = 0 \/ v <= Ceiling \/ Fault = "ceiling"

\* The check's answer: the newest version, taken when it is installable; or the check failed (no answer).
Checked == /\ phase = "checking"
           /\ \/ /\ Installable(latest)
                 /\ phase' = "waiting" /\ target' = latest
              \/ /\ ~Installable(latest)
                 /\ phase' = "idle" /\ target' = 0
              \/ phase' = "idle" /\ target' = 0
           /\ outcome' = "none"
           /\ UNCHANGED <<onDisk, now, latest, installed, known, lastCheck, never, refused, held, tooOld, tooOldSeen, keep,
                          crashes, turns, installs, cut, early>>

\* A safe moment: the step begins, the program pinned to the version installed.
\* v2: one updated beside its old version begins while turns run (their file is not touched); one in place waits for
\* no turn. The fault inplacebusy takes an in-place harness for one updated beside.
Begin == /\ phase = "waiting"
         /\ Quiet \/ Beside \/ Fault \in {"busy", "inplacebusy"}
         /\ phase' = "updating"
         /\ keep' = installed
         /\ cut' = (cut \/ (~Quiet /\ ~Beside /\ Fault # "inplacebusy"))
         /\ UNCHANGED <<onDisk, now, latest, installed, known, target, lastCheck, never, refused, held, tooOld, tooOldSeen,
                        outcome, crashes, turns, installs, early>>

\* The install: the version the check found (a harness that checks names it), else the newest. It may leave the
\* program answering no version. Nothing newer, or an install that failed with nothing changed, ends the step.
\* Beside, the vendor's installer may remove the version before (del: whether `codex update` keeps earlier releases is
\* not established); the step puts it back from the copy before the canary runs (update(): old_gone), so what is on
\* disk after the install is as before. The fault norestore leaves it removed.
AfterInstall(del) == IF del /\ Fault = "norestore" THEN onDisk \ {installed} ELSE onDisk

Install == /\ phase = "updating"
           /\ LET v == IF CanCheck THEN target ELSE latest IN
                 \/ /\ v > installed
                    /\ installed' = v
                    /\ installs' = [installs EXCEPT ![v] = @ + 1]
                    /\ \E del \in BOOLEAN :
                          onDisk' = IF Beside THEN AfterInstall(del) \cup {v} ELSE (onDisk \ {installed}) \cup {v}
                    /\ phase' = "canary"
                    /\ UNCHANGED <<target, keep, outcome, held>>
                 \/ /\ installed' = NoVersion
                    /\ \E del \in BOOLEAN : onDisk' = IF Beside THEN AfterInstall(del) ELSE onDisk \ {installed}
                    /\ phase' = "canary"
                    /\ UNCHANGED <<installs, target, keep, outcome, held>>
                 \/ /\ phase' = "idle" /\ target' = 0 /\ keep' = 0
                    /\ outcome' \in {"same", "failed"}
                    \* a failure may be its updater refusing an install it cannot update (Codex placed by hand):
                    \* then it is updated by hand only, like a hold, until another version is installed
                    /\ held' \in IF outcome' = "failed" THEN {held, installed} ELSE {held}
                    /\ UNCHANGED <<onDisk, installed, installs>>
           /\ UNCHANGED <<now, latest, known, lastCheck, never, refused, tooOld, tooOldSeen, crashes, turns, cut,
                          early>>

\* The canary: every AI on the harness checked on the new version. One that was ready and is not, or a program that
\* answers no version, sends it back. "No version" is never a refused version.
Canary == /\ phase = "canary"
          /\ LET broken == installed \in Breaks /\ Fault # "keep"
                 dead == installed = NoVersion /\ Fault # "noback" IN
             IF broken \/ dead
                THEN /\ installed' = keep
                     /\ onDisk' = onDisk \cup {keep}
                     /\ refused' = IF Fault = "retry" \/ dead THEN refused ELSE refused \cup {installed}
                     /\ held' = IF CanCheck \/ Fault = "retry" \/ dead THEN held ELSE keep
                     /\ outcome' = "back"
                ELSE /\ outcome' = IF installed = NoVersion THEN "failed" ELSE "applied"
                     /\ UNCHANGED <<onDisk, installed, refused, held>>
          /\ phase' = "idle" /\ target' = 0 /\ keep' = 0
          /\ UNCHANGED <<now, latest, known, lastCheck, never, tooOld, tooOldSeen, crashes, turns, installs, cut, early>>

\* Read back in the middle of a step: at a safe moment, the way back begins.
\* v2, as v1's sibling (rowan/harness-update-busy-fleet): beside, while turns run too; the way back only switches links
\* back and puts back a version before that is gone, never a file a turn runs.
ResumeBegin == /\ phase = "interrupted"
               /\ Quiet \/ Beside
               /\ phase' = "recovering"
               /\ UNCHANGED <<onDisk, now, latest, installed, known, target, lastCheck, never, refused, held, tooOld,
                              tooOldSeen, keep, outcome, crashes, turns, installs, cut, early>>

\* The version before goes back (the version tried was never judged, so it is not refused).
Recover == /\ phase = "recovering"
           /\ installed' = keep
           /\ onDisk' = onDisk \cup {keep}
           /\ outcome' = IF installed = keep THEN "same" ELSE "back"
           /\ phase' = "idle" /\ target' = 0 /\ keep' = 0
           /\ UNCHANGED <<now, latest, known, lastCheck, never, refused, held, tooOld, tooOldSeen, crashes, turns,
                          installs, cut, early>>

Check == CheckWhen(FALSE)
Look == LookWhen(FALSE)

Next == \/ CheckWhen(TRUE) \/ LookWhen(TRUE)
        \/ Tick \/ Publish \/ RefusedOld \/ Crash
        \/ \E a \in AIs : Start(a) \/ End(a)
        \/ FirstLook \/ Check \/ Look \/ Checked \/ Begin \/ Install \/ Canary \/ ResumeBegin \/ Recover

Spec == Init /\ [][Next]_vars

\* ---- properties ----

TypeOK == /\ now \in 0..MaxTime
          /\ latest \in Versions /\ installed \in 0..MaxVersion
          /\ known \in BOOLEAN
          /\ phase \in Phases
          /\ target \in 0..MaxVersion
          /\ refused \subseteq Versions
          /\ held \in 0..MaxVersion
          /\ tooOldSeen \in 0..MaxVersion
          /\ keep \in 0..MaxVersion
          /\ outcome \in Outcomes
          /\ crashes \in 0..MaxCrashes
          /\ turns \in [AIs -> 0..MaxVersion]
          /\ installs \in [Versions -> Nat]
          /\ onDisk \subseteq Versions
          /\ State \in States

\* An update never cuts a turn: it begins with no turn open on the harness, or, beside the old version, leaves the
\* turns' files as they are (TurnsKeepTheirFile).
NeverCut == ~cut

\* No running turn's program file is taken from under it: each runs a version on disk, or, after a stop in the middle
\* of a step, the kept copy of the version before.
TurnsKeepTheirFile == \A a \in AIs : turns[a] # 0 =>
                          \/ turns[a] \in onDisk
                          \/ phase \in {"interrupted", "recovering"} /\ turns[a] = keep

\* A version that stops a ready AI is never left installed: once the step ends, the version is one that does not.
NoBreakerKept == ~Updating => installed \notin Breaks

\* A step never ends leaving a program that answers no version: a failed update goes back to the working one.
AlwaysAVersion == ~Updating => installed # NoVersion

\* No turn ever runs on a version under trial or refused: a start during the step (or after a stop in the middle of
\* one) runs the version before it.
TurnsOnGood == \A a \in AIs : turns[a] \notin Breaks

\* A version refused is never tried again: each version that stops an AI is installed at most once, and once more for
\* each stop that cut its trial short (a trial never judged is not a refusal: the version goes back unrefused).
BrokenOnce == \A v \in Breaks : installs[v] <= 1 + crashes

\* No check runs before it is due: once per interval on the timer, once per version for a too-old start.
NotEarly == ~early

\* Nothing past a declared ceiling is ever installed.
UnderCeiling == Ceiling = 0 \/ \A v \in Versions : v > Ceiling => installs[v] = 0

\* A harness the person pinned is never updated.
PinHolds == PersonPin => \A v \in Versions : installs[v] = 0

\* Nothing is checked or installed before the version installed was read.
ReadFirst == ~known => phase = "idle" /\ never /\ \A v \in Versions : installs[v] = 0
=============================================================================
