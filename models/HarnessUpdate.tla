---------------------------- MODULE HarnessUpdate ----------------------------
(***************************************************************************)
(* Keeping a command-line harness up to date (the owner, 2026-12-01: "OK *)
(* I think i would like nexus to do the claude update (and equivalent   *)
(* updates for command line harnesses automatically)"; docs/harness-       *)
(* updates.md; src/server/harness_update.h). One harness: the server's     *)
(* book of it (Engine: phase, the version installed, the newest a check    *)
(* found, when it last checked, the versions it refused, the hold after a  *)
(* refusal, the version a too-old start was checked for) and the update    *)
(* step run at a safe moment (harness::update: install, the canary, the    *)
(* way back), with the AIs on the harness starting and ending turns.       *)
(*                                                                         *)
(* A check runs at most once per Interval, and once more when an AI's      *)
(* start is refused for a version too old, once per version installed. A   *)
(* harness that can say the newest version without installing (CanCheck:   *)
(* Claude, Codex) is checked at once and waits for a safe moment only to   *)
(* install; one that cannot (the updater itself is the check) waits for a  *)
(* safe moment to run it, and is never run while a ceiling is declared     *)
(* (it could not keep under it). A safe moment: no turn open on any AI of  *)
(* the harness (no background work is a turn here); or, for a harness     *)
(* whose install puts the new version in a file of its own and switches a  *)
(* link to it (Beside: Claude, Codex, Grok, harness::besideInstall), any   *)
(* moment (BeginBeside): a running turn keeps the file it started from,    *)
(* which the install never writes (TurnBinaryUnchanged), so the install   *)
(* need not wait for a moment that a busy fleet never has (12-22: Claude   *)
(* Code 2.1.355 waited all day). While the step runs,                      *)
(* a start uses the version that was installed (the program pinned to its *)
(* real file, Drivers::pinPrograms), never the one being tried. After the  *)
(* install the canary checks every AI on the harness; a version that stops *)
(* an AI that was ready (Breaks) goes back to the version before, is       *)
(* refused, and is never installed again; a harness that cannot check      *)
(* without installing is held on the version it went back to until that   *)
(* version changes by other hands.                                         *)
(*                                                                         *)
(* The files: each version's file is named by the version it was placed   *)
(* for (disk), and a turn runs the file of the version it started on. An   *)
(* install places its version's file; it never writes another, nor one a  *)
(* turn runs. A harness whose updater rewrites its program's file          *)
(* (Antigravity's `agy update`) is not Beside: its step begins only at a   *)
(* quiet moment, as before.                                                *)
(*                                                                         *)
(* Not modelled: the check's and the install's failures beyond "nothing    *)
(* changed" (both are branches here), the person changing the version by   *)
(* hand (it only lifts a hold), the store of the book across a restart     *)
(* (harness-updates in the server's directory; a restart reads it back).   *)
(*                                                                         *)
(* Fault names a planted bug for a reversed witness ("none" for the spec): *)
(*   busy     the update begins with a turn open (updates during a turn)   *)
(*   keep     the canary's verdict is ignored: a version that stops an AI  *)
(*            is kept                                                      *)
(*   retry    a refusal is not remembered: the broken version is found and *)
(*            installed again at every check                               *)
(*   rate     a check runs whenever the book is idle, not once per interval*)
(*   nopin    a start during the update runs the version being tried       *)
(*   ceiling  a check takes a version past the declared ceiling            *)
(*   inplace  a harness taken as Beside whose install rewrites the file the *)
(*            program resolves to: the install replaces the binary a       *)
(*            running turn uses                                            *)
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
          Beside,       \* its install places the new version beside the one running turns use (a link switched)
          Fault

ASSUME Fault \in {"none", "busy", "keep", "retry", "rate", "nopin", "ceiling", "inplace"}
ASSUME Beside \in BOOLEAN
ASSUME Initial \in 1..MaxVersion /\ Initial \notin Breaks /\ Breaks \subseteq 1..MaxVersion

Versions == 1..MaxVersion
Phases == {"idle", "checking", "waiting", "updating", "canary"}

VARIABLES now,        \* the clock
          latest,     \* the newest version the vendor publishes
          installed,  \* the version the harness's program resolves to
          phase,
          target,     \* the newest version a check found and nexus may install (0: none)
          lastCheck,  \* when the last check on the timer ran (-1 as 0 with never: see Never)
          never,      \* no check has run on the timer
          refused,    \* the versions the canary refused
          held,       \* a harness that cannot check: the version it went back to after a refusal (0: not held)
          tooOld,     \* an AI's start was refused for a version too old, not yet checked for
          tooOldSeen, \* the version a too-old start was last checked for (0: none)
          keep,       \* during the update: the version before it, which starts use and a refusal goes back to
          turns,      \* each AI's open turn, by the version it runs (0: none)
          disk,       \* the version the file placed for each version holds (0: no such file)
          installs,   \* history: how many times each version was installed
          cut,        \* history: an update that is not Beside began with a turn open
          early       \* history: a check ran that was not due

vars == <<now, latest, installed, phase, target, lastCheck, never, refused, held, tooOld, tooOldSeen, keep, turns,
          disk, installs, cut, early>>

Init == /\ now = 0
        /\ latest = Initial
        /\ installed = Initial
        /\ phase = "idle"
        /\ target = 0
        /\ lastCheck = 0
        /\ never = TRUE
        /\ refused = {}
        /\ held = 0
        /\ tooOld = FALSE
        /\ tooOldSeen = 0
        /\ keep = 0
        /\ turns = [a \in AIs |-> 0]
        /\ disk = [v \in Versions |-> IF v = Initial THEN Initial ELSE 0]
        /\ installs = [v \in Versions |-> 0]
        /\ cut = FALSE
        /\ early = FALSE

Updating == phase \in {"updating", "canary"}

\* The version a start runs: during the update, the one before it (pinned); otherwise the one installed.
Program == IF Updating /\ Fault # "nopin" THEN keep ELSE installed

Quiet == \A a \in AIs : turns[a] = 0

\* The file the program resolves to, and the file a running turn runs: its version's own; with the fault, the one file
\* the updater rewrites.
ProgFile == IF Fault = "inplace" THEN Initial ELSE installed
RunFile(a) == IF Fault = "inplace" THEN Initial ELSE turns[a]

DueTimer == Interval > 0 /\ (never \/ now >= lastCheck + Interval)
DueOld == tooOld /\ tooOldSeen # installed

\* ---- the world ----

Tick == /\ now < MaxTime
        /\ now' = now + 1
        /\ UNCHANGED <<latest, installed, phase, target, lastCheck, never, refused, held, tooOld, tooOldSeen, keep,
                       turns, disk, installs, cut, early>>

Publish == /\ latest < MaxVersion
           /\ latest' = latest + 1
           /\ UNCHANGED <<now, installed, phase, target, lastCheck, never, refused, held, tooOld, tooOldSeen, keep,
                          turns, disk, installs, cut, early>>

\* An AI's start is refused for a version too old (the Claude driver's floor; the server reads it off the readiness
\* check's reason).
RefusedOld == /\ ~tooOld
              /\ tooOld' = TRUE
              /\ UNCHANGED <<now, latest, installed, phase, target, lastCheck, never, refused, held, tooOldSeen, keep,
                             turns, disk, installs, cut, early>>

Start(a) == /\ turns[a] = 0
            /\ turns' = [turns EXCEPT ![a] = Program]
            /\ UNCHANGED <<now, latest, installed, phase, target, lastCheck, never, refused, held, tooOld,
                           tooOldSeen, keep, disk, installs, cut, early>>

End(a) == /\ turns[a] # 0
          /\ turns' = [turns EXCEPT ![a] = 0]
          /\ UNCHANGED <<now, latest, installed, phase, target, lastCheck, never, refused, held, tooOld, tooOldSeen,
                         keep, disk, installs, cut, early>>

\* ---- the book (Engine::next, checked, updated) and the step (harness::update) ----

\* A check is due: on the timer, or for a too-old start once per version installed. A harness held after a refusal only
\* has its version read (Look). A harness that cannot check is run only with no ceiling declared.
CheckWhen(asked) == /\ phase = "idle"
                    /\ ~PersonPin
                    /\ asked \/ DueTimer \/ DueOld \/ Fault = "rate"
                    /\ held # installed
                    /\ CanCheck \/ Ceiling = 0
                    /\ phase' = IF CanCheck THEN "checking" ELSE "waiting"
                    /\ early' = (early \/ ~(asked \/ DueTimer \/ DueOld))
                    /\ IF asked \/ DueTimer \/ ~DueOld THEN lastCheck' = now /\ never' = FALSE
                                              ELSE UNCHANGED <<lastCheck, never>>
                    /\ tooOldSeen' = IF DueOld THEN installed ELSE tooOldSeen
                    /\ tooOld' = FALSE
                    /\ UNCHANGED <<now, latest, installed, target, refused, held, keep, turns, disk, installs, cut>>

\* A held harness's version read on the timer, nothing installed (a person's own update lifts the hold).
LookWhen(asked) == /\ phase = "idle"
                   /\ ~PersonPin
                   /\ held # 0 /\ held = installed
                   /\ (asked \/ DueTimer)
                   /\ lastCheck' = now /\ never' = FALSE
                   /\ UNCHANGED <<now, latest, installed, phase, target, refused, held, tooOld, tooOldSeen, keep,
                                  turns, disk, installs, cut, early>>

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
           /\ UNCHANGED <<now, latest, installed, lastCheck, never, refused, held, tooOld, tooOldSeen, keep, turns,
                          disk, installs, cut, early>>

\* A safe moment: the step begins, the program pinned to the version installed.
Begin == /\ phase = "waiting"
         /\ Quiet \/ Fault = "busy"
         /\ phase' = "updating"
         /\ keep' = installed
         /\ cut' = (cut \/ ~Quiet)
         /\ UNCHANGED <<now, latest, installed, target, lastCheck, never, refused, held, tooOld, tooOldSeen, turns,
                        disk, installs, early>>

\* The step begins beside running turns: a harness whose install places the new version in a file of its own and
\* switches a link (Beside). The running turns keep the file they started from; starts are pinned as in Begin.
BeginBeside == /\ phase = "waiting"
               /\ Beside
               /\ ~Quiet
               /\ phase' = "updating"
               /\ keep' = installed
               /\ UNCHANGED <<now, latest, installed, target, lastCheck, never, refused, held, tooOld, tooOldSeen,
                              turns, disk, installs, cut, early>>

\* The install: the version the check found (a harness that checks names it, or its newest is held to it), else the
\* newest, placed in a file of its own and the program's link switched to it. Nothing newer, or an install that
\* failed, ends the step with nothing changed.
Install == /\ phase = "updating"
           /\ LET v == IF CanCheck THEN target ELSE latest IN
                 \/ /\ v > installed
                    /\ installed' = v
                    /\ disk' = IF Fault = "inplace" THEN [disk EXCEPT ![ProgFile] = v] ELSE [disk EXCEPT ![v] = v]
                    /\ installs' = [installs EXCEPT ![v] = @ + 1]
                    /\ phase' = "canary"
                    /\ UNCHANGED <<target, keep>>
                 \/ /\ phase' = "idle" /\ target' = 0 /\ keep' = 0
                    /\ UNCHANGED <<installed, disk, installs>>
           /\ UNCHANGED <<now, latest, lastCheck, never, refused, held, tooOld, tooOldSeen, turns, cut, early>>

\* The canary: every AI on the harness checked on the new version. One that was ready and is not sends it back.
Canary == /\ phase = "canary"
          /\ IF installed \in Breaks /\ Fault # "keep"
                THEN /\ installed' = keep
                     /\ refused' = IF Fault = "retry" THEN refused ELSE refused \cup {installed}
                     /\ held' = IF CanCheck \/ Fault = "retry" THEN held ELSE keep
                ELSE UNCHANGED <<installed, refused, held>>
          \* Going back switches the link back to the file kept beside (nothing written); with the fault, the copy kept
          \* is put back over the one file.
          /\ disk' = IF installed \in Breaks /\ Fault = "inplace" THEN [disk EXCEPT ![ProgFile] = keep] ELSE disk
          /\ phase' = "idle" /\ target' = 0 /\ keep' = 0
          /\ UNCHANGED <<now, latest, lastCheck, never, tooOld, tooOldSeen, turns, installs, cut, early>>

Check == CheckWhen(FALSE)
Look == LookWhen(FALSE)

Next == \/ CheckWhen(TRUE) \/ LookWhen(TRUE)
        \/ Tick \/ Publish \/ RefusedOld
        \/ \E a \in AIs : Start(a) \/ End(a)
        \/ Check \/ Look \/ Checked \/ Begin \/ BeginBeside \/ Install \/ Canary

Spec == Init /\ [][Next]_vars

\* ---- properties ----

TypeOK == /\ now \in 0..MaxTime
          /\ latest \in Versions /\ installed \in Versions
          /\ phase \in Phases
          /\ target \in 0..MaxVersion
          /\ refused \subseteq Versions
          /\ held \in 0..MaxVersion
          /\ tooOldSeen \in 0..MaxVersion
          /\ keep \in 0..MaxVersion
          /\ turns \in [AIs -> 0..MaxVersion]
          /\ disk \in [Versions -> 0..MaxVersion]
          /\ installs \in [Versions -> Nat]

\* An update never cuts a turn: one that is not Beside begins only with no turn open on the harness.
NeverCut == ~cut

\* No running turn's binary changes under it: the file each turn started from still holds the version it started on.
TurnBinaryUnchanged == \A a \in AIs : turns[a] # 0 => disk[RunFile(a)] = turns[a]

\* A version that stops a ready AI is never left installed: once the step ends, the version is one that does not.
NoBreakerKept == ~Updating => installed \notin Breaks

\* No turn ever runs on a version under trial or refused: a start during the step runs the version before it.
TurnsOnGood == \A a \in AIs : turns[a] \notin Breaks

\* A version refused is never tried again: each version that stops an AI is installed at most once.
BrokenOnce == \A v \in Breaks : installs[v] <= 1

\* No check runs before it is due: once per interval on the timer, once per version for a too-old start.
NotEarly == ~early

\* Nothing past a declared ceiling is ever installed.
UnderCeiling == Ceiling = 0 \/ \A v \in Versions : v > Ceiling => installs[v] = 0

\* A harness the person pinned is never updated.
PinHolds == PersonPin => \A v \in Versions : installs[v] = 0
=============================================================================
