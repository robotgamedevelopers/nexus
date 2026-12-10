------------------------------- MODULE CoreBoot -------------------------------
(***************************************************************************)
(* nexus core, layer 2: boot and fallback core (core/boot/boot.h). The     *)
(* launcher, `current` and `fallback`, the first-start-good mark, booting  *)
(* back, and `core install`, over the durable steps of layer 1.            *)
(*                                                                         *)
(* The layout under the root: cores/<id>/ holds a placed build (its        *)
(* executable, and its marks: `tried` before its first start, `good` once  *)
(* it passed its own checks, `refused` once it failed them); `current` and *)
(* `fallback` are link files naming a build. Each link and mark is written *)
(* by durable_replace, so it is whole and durable when written (layer 1,   *)
(* CoreDurable.tla), and is one step here. Placing a build is two layer-1  *)
(* calls, durable_make_directory and durable_replace: its directory entry  *)
(* is on disk only once the parent directory is flushed, so placedMem and  *)
(* placedDisk are kept apart (the layout part of this model).              *)
(*                                                                         *)
(* Actors: the launcher (one at a time, under boot.lock), the core it      *)
(* started (which writes its own `good` mark, or crashes, or hangs, or     *)
(* takes the whole host down in its first start), the installer (under    *)
(* install.lock), the OS (writes a directory back at any time), and the    *)
(* world (the launcher or installer dies, the power fails: a bounded       *)
(* number of times; a core that takes the host down is not bounded). A     *)
(* launcher's death ends its core (the lifeline: the core's standard input *)
(* is the launcher's end of a pair, and its end means exit).               *)
(*                                                                         *)
(* Mode "boot" is the code. The reversed witnesses (witnesses/):           *)
(*   "noplacesync"  the build's directory is not flushed into its parent   *)
(*                  before `current` names it: a power loss leaves a link  *)
(*                  to nothing (LinksValid fails)                          *)
(*   "earlypromote" `fallback` is pointed at a build at its first start,   *)
(*                  before its mark (FallbackGood fails)                   *)
(*   "killnoreap"   at the deadline the build is refused while its process *)
(*                  still runs: it then writes `good` (GoodNotRefused)     *)
(*   "notried"      no `tried` mark before a first start: a build that     *)
(*                  takes the host down is started again forever           *)
(*                  (Settles fails)                                        *)
(*   "nodeadline"   no deadline on the first start: a build that hangs     *)
(*                  holds the launcher forever (Settles fails)             *)
(*   "cutrefuse"    a first start cut short once (the launcher died, the   *)
(*                  power failed) refuses the build: a sound core is       *)
(*                  refused for the world's fault (SoundNeverRefused)      *)
(*   "exitonapp"    the core ends, or never marks, when the application is *)
(*                  bad: a sound core is refused for the application's     *)
(*                  fault (SoundNeverRefused). The old `core run`.         *)
(*                                                                         *)
(* Sound is the cores with no fault of their own: started, they mark       *)
(* themselves good, whatever the application does (appBad, the world's),   *)
(* and never end, hang or take the host down before it. The rest may do    *)
(* anything. A first start begun is counted in its `tried` mark (starts);  *)
(* one cut short is begun again until FirstStarts have begun.              *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS Cores, Mode, MaxCrashes, Sound, FirstStarts

ASSUME Mode \in {"boot", "noplacesync", "earlypromote", "killnoreap", "notried", "nodeadline", "cutrefuse", "exitonapp"}
ASSUME Sound \subseteq Cores /\ FirstStarts \in Nat \ {0}

None == 0
\* The core set up at home (the first install, started good, with physical access).
First == CHOOSE c \in Cores : \A d \in Cores : c <= d

VARIABLES
    placedMem,   \* builds whose directory and executable the OS shows
    placedDisk,  \* builds whose directory and executable are on disk
    current,     \* the link `current`
    fallback,    \* the link `fallback`
    good,        \* builds with a `good` mark
    tried,       \* builds with a `tried` mark
    refused,     \* builds with a `refused` mark
    lpc,         \* the launcher's next step
    target,      \* the build the launcher is starting
    core,        \* the build whose process runs (None for none)
    ipc,         \* the installer's next step
    inst,        \* the build being installed
    crashes,     \* deaths and power losses so far
    starts,      \* each build's first starts begun (the count in its `tried` mark)
    appBad       \* the application the cores run is bad (the world's choice)

vars == <<placedMem, placedDisk, current, fallback, good, tried, refused, lpc, target, core, ipc, inst, crashes, starts,
          appBad>>

\* The core may end or hang before its mark: a core with a fault of its own, or (the old `core run`) a sound one whose
\* application is bad.
MayFail(c) == c \notin Sound \/ (Mode = "exitonapp" /\ appBad)

Init ==
    /\ placedMem = {First} /\ placedDisk = {First}
    /\ current = First /\ fallback = First
    /\ good = {First} /\ tried = {First} /\ refused = {}
    /\ lpc = "down" /\ target = None /\ core = None
    /\ ipc = "idle" /\ inst = None
    /\ crashes = 0
    /\ starts = [c \in Cores |-> IF c = First THEN 1 ELSE 0]
    /\ appBad \in BOOLEAN

----------------------------------------------------------------------------
\* The launcher. Start takes boot.lock, reads both links and decides, writing at most one mark.

Start ==
    /\ lpc = "down"
    /\ LET c == current IN
       CASE c \in good ->
                /\ lpc' = "prepromote" /\ target' = c
                /\ UNCHANGED <<tried, refused, fallback, starts>>
         [] c \in refused ->
                /\ lpc' = "spawn" /\ target' = fallback
                /\ UNCHANGED <<tried, refused, fallback, starts>>
         [] c \in tried /\ (starts[c] >= FirstStarts \/ Mode = "cutrefuse") ->
                \* first starts that ended with no verdict (the launcher or the host died), FirstStarts of them: refused
                /\ refused' = refused \cup {c}
                /\ lpc' = "spawn" /\ target' = fallback
                /\ UNCHANGED <<tried, fallback, starts>>
         [] OTHER ->
                \* a first start, or one begun again after one was cut short
                /\ tried' = IF Mode = "notried" THEN tried ELSE tried \cup {c}
                /\ starts' = IF Mode = "notried" THEN starts ELSE [starts EXCEPT ![c] = @ + 1]
                /\ fallback' = IF Mode = "earlypromote" THEN c ELSE fallback
                /\ lpc' = "spawnfirst" /\ target' = c
                /\ UNCHANGED refused
    /\ UNCHANGED <<placedMem, placedDisk, current, good, core, ipc, inst, crashes, appBad>>

\* A good `current` is made the fallback (again, if a death came between its mark and its promotion), then started.
PrePromote ==
    /\ lpc = "prepromote"
    /\ fallback' = target
    /\ lpc' = "spawn"
    /\ UNCHANGED <<placedMem, placedDisk, current, good, tried, refused, target, core, ipc, inst, crashes, starts, appBad>>

SpawnFirst ==
    /\ lpc = "spawnfirst"
    /\ core' = target
    /\ lpc' = "first"
    /\ UNCHANGED <<placedMem, placedDisk, current, fallback, good, tried, refused, target, ipc, inst, crashes, starts, appBad>>

Spawn ==
    /\ lpc = "spawn"
    /\ core' = target
    /\ lpc' = "run"
    /\ UNCHANGED <<placedMem, placedDisk, current, fallback, good, tried, refused, target, ipc, inst, crashes, starts, appBad>>

\* The launcher sees the mark while the build runs.
SeeGood ==
    /\ lpc = "first" /\ target \in good
    /\ lpc' = "promote"
    /\ UNCHANGED <<placedMem, placedDisk, current, fallback, good, tried, refused, target, core, ipc, inst, crashes, starts, appBad>>

\* No mark by the deadline: the build's group is killed and reaped. Mode "killnoreap" goes on without the kill.
Deadline ==
    /\ lpc = "first" /\ Mode # "nodeadline"
    /\ target \notin good /\ MayFail(target)
    /\ core' = IF Mode = "killnoreap" THEN core ELSE None
    /\ lpc' = "judge"
    /\ UNCHANGED <<placedMem, placedDisk, current, fallback, good, tried, refused, target, ipc, inst, crashes, starts, appBad>>

\* The first start is over (the build ended or was killed): good if it wrote its mark, else refused and the fallback
\* started in its place.
Judge ==
    /\ lpc = "judge"
    /\ IF target \in good
         THEN /\ lpc' = "promote"
              /\ UNCHANGED <<refused, target, starts, appBad>>
         ELSE /\ refused' = refused \cup {target}
              /\ target' = fallback
              /\ lpc' = "spawn"
    /\ UNCHANGED <<placedMem, placedDisk, current, fallback, good, tried, core, ipc, inst, crashes, starts, appBad>>

Promote ==
    /\ lpc = "promote"
    /\ fallback' = target
    /\ lpc' = IF core # None THEN "run" ELSE "down"
    /\ UNCHANGED <<placedMem, placedDisk, current, good, tried, refused, target, core, ipc, inst, crashes, starts, appBad>>

----------------------------------------------------------------------------
\* The core the launcher started.

\* Its own checks passed: it writes its `good` mark.
CoreMarkGood ==
    /\ core # None /\ core \notin good
    /\ ~(Mode = "exitonapp" /\ appBad)
    /\ good' = good \cup {core}
    /\ UNCHANGED <<placedMem, placedDisk, current, fallback, tried, refused, lpc, target, core, ipc, inst, crashes, starts, appBad>>

\* It ends (an exit or a crash), and the launcher reaps it. A launcher running a core returns when it ends; the
\* service manager (or the boot loop) starts the launcher again.
CoreExit ==
    /\ core # None /\ lpc \in {"first", "promote", "run"}
    /\ (lpc = "first" /\ core \notin good) => MayFail(core)
    /\ core' = None
    /\ lpc' = CASE lpc = "first" -> "judge" [] lpc = "run" -> "down" [] OTHER -> lpc
    /\ UNCHANGED <<placedMem, placedDisk, current, fallback, good, tried, refused, target, ipc, inst, crashes, starts, appBad>>

\* In its first start it takes the host down (it kills its launcher, exhausts the machine, panics the kernel): not
\* bounded, since a build may do it every time it is started.
KillsHost ==
    /\ lpc = "first" /\ core # None /\ core \notin good /\ core \notin Sound
    /\ lpc' = "down" /\ core' = None /\ target' = None
    /\ ipc' = "idle" /\ inst' = None
    /\ placedMem' = placedDisk
    /\ UNCHANGED <<placedDisk, current, fallback, good, tried, refused, crashes, starts, appBad>>

----------------------------------------------------------------------------
\* `core install`: places a build (its directory, flushed into its parent, then its executable; a build already
\* placed is kept as it is), then points `current` at it. It refuses a refused build and the build already current;
\* installing an older good build is how a person rolls back by hand.

Place(n) ==
    /\ ipc = "idle" /\ n \notin refused /\ n # current
    /\ placedMem' = placedMem \cup {n}
    /\ placedDisk' = IF Mode = "noplacesync" THEN placedDisk ELSE placedDisk \cup {n}
    /\ ipc' = "placed" /\ inst' = n
    /\ UNCHANGED <<current, fallback, good, tried, refused, lpc, target, core, crashes, starts, appBad>>

Link ==
    /\ ipc = "placed"
    /\ current' = inst
    /\ ipc' = "idle" /\ inst' = None
    /\ UNCHANGED <<placedMem, placedDisk, fallback, good, tried, refused, lpc, target, core, crashes, starts, appBad>>

----------------------------------------------------------------------------
\* The OS and the world.

FlushPlace ==
    /\ placedDisk # placedMem
    /\ placedDisk' = placedMem
    /\ UNCHANGED <<placedMem, current, fallback, good, tried, refused, lpc, target, core, ipc, inst, crashes, starts, appBad>>

\* (At "down" too: a launcher that dies right after its core ended changes nothing.)
LauncherDie ==
    /\ crashes < MaxCrashes
    /\ lpc' = "down" /\ core' = None /\ target' = None
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<placedMem, placedDisk, current, fallback, good, tried, refused, ipc, inst, starts, appBad>>

InstallDie ==
    /\ ipc = "placed" /\ crashes < MaxCrashes
    /\ ipc' = "idle" /\ inst' = None
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<placedMem, placedDisk, current, fallback, good, tried, refused, lpc, target, core, starts, appBad>>

\* The application the cores run goes bad, or is mended (a person places another).
AppTurns ==
    /\ appBad' = ~appBad
    /\ UNCHANGED <<placedMem, placedDisk, current, fallback, good, tried, refused, lpc, target, core, ipc, inst, crashes,
                   starts>>

\* What the OS showed becomes what was on disk; links and marks were durable when written.
PowerLoss ==
    /\ crashes < MaxCrashes
    /\ lpc' = "down" /\ core' = None /\ target' = None
    /\ ipc' = "idle" /\ inst' = None
    /\ placedMem' = placedDisk
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<placedDisk, current, fallback, good, tried, refused, starts, appBad>>

Next ==
    \/ Start \/ PrePromote \/ SpawnFirst \/ Spawn \/ SeeGood \/ Deadline \/ Judge \/ Promote
    \/ CoreMarkGood \/ CoreExit \/ KillsHost
    \/ \E n \in Cores : Place(n)
    \/ Link \/ FlushPlace \/ LauncherDie \/ InstallDie \/ PowerLoss \/ AppTurns

\* The launcher's own steps are fair, and so is finishing an install; the core's are not (it may hang), but for a
\* sound core's mark.
Fairness ==
    /\ WF_vars(Start) /\ WF_vars(PrePromote) /\ WF_vars(SpawnFirst) /\ WF_vars(Spawn)
    /\ WF_vars(SeeGood) /\ WF_vars(Deadline) /\ WF_vars(Judge) /\ WF_vars(Promote) /\ WF_vars(Link)
    /\ WF_vars(core \in Sound /\ CoreMarkGood)

Spec == Init /\ [][Next]_vars /\ Fairness

----------------------------------------------------------------------------

TypeOK ==
    /\ placedDisk \subseteq placedMem /\ placedMem \subseteq Cores
    /\ current \in Cores /\ fallback \in Cores
    /\ good \subseteq Cores /\ tried \subseteq Cores /\ refused \subseteq Cores
    /\ lpc \in {"down", "prepromote", "spawnfirst", "spawn", "first", "judge", "promote", "run"}
    /\ target \in Cores \cup {None} /\ core \in Cores \cup {None}
    /\ ipc \in {"idle", "placed"} /\ inst \in Cores \cup {None}
    /\ crashes \in 0..MaxCrashes
    /\ starts \in [Cores -> 0..FirstStarts] /\ appBad \in BOOLEAN

\* Neither link ever names a build a power loss would take away.
LinksValid == current \in placedDisk /\ fallback \in placedDisk

\* A build that never reached good is never the fallback.
FallbackGood == fallback \in good

\* There is always a bootable core: the fallback, placed on disk, good, never refused.
Bootable == fallback \in (placedDisk \cap good) \ refused

\* A core with no fault of its own is never refused: not for a bad application, not for a power loss in its first
\* start (the brief's "a good core is never refused for an app fault").
SoundNeverRefused == refused \cap Sound = {}

\* A build is good or refused, never both.
GoodNotRefused == good \cap refused = {}

\* The launcher runs only a good build as anything but its first start, and never a refused one.
RunGood == lpc = "run" => (target \in good /\ core = target)
NeverRunRefused == core # None => core \notin refused

\* Every first start is recorded before it begins.
FirstTried == lpc \in {"spawnfirst", "first"} => target \in tried

\* After any sequence of crashes (finitely many, from the world; any number from builds that take the host down),
\* the launcher ends on a core that started good: from some point on every core it runs is good, and it runs one
\* again and again (or for ever).
Settles == <>[](core # None => core \in good)
Runs == []<>(lpc = "run")
=============================================================================
