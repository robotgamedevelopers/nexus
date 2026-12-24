------------------------- MODULE TabLabelForeground -------------------------
(***************************************************************************)
(* The foreground a terminal tab's label observes each title with:         *)
(* TabLabel.tla's label, fed by nexus::PraxTerminals (src/terminals.cpp    *)
(* observe and run) through the title wait of src/terminal_watch.h         *)
(* (waitTitle, titleRoundDone).                                            *)
(*                                                                         *)
(* TabLabel takes a title it observes outside a session as the tab's own,  *)
(* the label to return to after the next session. So the remote label     *)
(* each title is observed with must be as of that title. The frame thread *)
(* reads no foreground; the poll thread reads it four times a second, or   *)
(* at once when asked. Taking a new title in the next frame, with the      *)
(* foreground of the last poll, observed ssh's first title before the poll *)
(* saw ssh, and the tab kept the remote's title after `exit`               *)
(* (window_terminal on Linux, 2026-12-12; witnesses/WLabelUngated).        *)
(*                                                                         *)
(* So a new title waits (pending): the frame asks for a poll round, and    *)
(* takes the title only once a round that began after the ask has          *)
(* committed, with that round's foreground. A poll round is three steps:   *)
(* it begins (its snapshot, and whether it covers the ask), reads the      *)
(* foreground outside the lock, and commits. The frame step is atomic:     *)
(* take() copies the committed foreground and the rounds done under the    *)
(* lock, then waitTitle, then TabLabel::observe.                           *)
(*                                                                         *)
(* The environment: the shell runs ssh to a remote and it ends; titles are *)
(* set by whoever is in the foreground (RemoteTitles by ssh's remote side, *)
(* the rest by the shell). Two assumptions about time. They are not       *)
(* guarantees the code makes: where the real world breaks them, a real    *)
(* fault can still happen (src/terminal_watch.h, residual risk):           *)
(*  - a session that set a title lasts until the tab names its remote (a  *)
(*    round is asked at the title's frame and runs at once; ssh's remote   *)
(*    side sets its first title a network round trip in), and the next    *)
(*    session starts once the tab has seen it end (within a poll, 250 ms): *)
(*    the guards of SshEnd and SshStart;                                   *)
(*  - a title the remote side set reaches the label within the session's   *)
(*    tail (kSessionTailSeconds, as TabLabel.tla's `late` assumes): no     *)
(*    late frame while one is owed (`owed`, a history variable: the       *)
(*    program's title is the remote side's and has not waited for a round; *)
(*    a title equal to the one taken waits for none, so it stays owed).    *)
(* Broken by: a session that sets its title and exits before the round's   *)
(* read (an ssh rc that sets the title, then exits at once); and the poll  *)
(* thread held by the WSL2 start probe for up to kWsl2ProbeTimeoutSeconds  *)
(* (60 s), longer than kSessionTailSeconds.                                *)
(***************************************************************************)
EXTENDS TabLabel

CONSTANT RemoteTitles       \* the titles ssh's remote side sets; the rest of Titles are the shell's

LocalTitles == Titles \ RemoteTitles

ASSUME RemoteTitles \subseteq Titles /\ "" \notin RemoteTitles

VARIABLES
    fg,         \* the remote label of the terminal's foreground: NoRemote for the shell
    prog,       \* the title the program set, as the terminal holds it (prTerminalTitle)
    titled,     \* the session in the foreground has set a title
    owed,       \* history: prog was set by the remote side, and the frame has not yet made it wait
    shared,     \* the remote of the foreground the poll thread last committed (watch_)
    phase,      \* the poll round: "idle", "begun" (snapshot taken), "read" (foreground read)
    covers,     \* the round in flight began after the waiting title's ask
    polled,     \* the remote that round read
    done,       \* a round that began after the waiting title's ask has committed
    seen,       \* the frame thread's copy of shared (seen_)
    taken,      \* TitleWait.taken: the title the label last took
    waiting,    \* TitleWait.waiting
    pending     \* TitleWait.round # 0: a title waits

labelVars == <<remote, before, after, masking, tail, last>>
envVars == <<fg, prog, titled>>
\* (owed is the environment's and the frame's both)
pollVars == <<shared, phase, covers, polled, done>>
frameVars == <<seen, taken, waiting, pending>>
fvars == <<labelVars, envVars, owed, pollVars, frameVars>>

FTypeOK ==
    /\ TypeOK
    /\ fg \in Remotes \cup {NoRemote}
    /\ prog \in Titles
    /\ titled \in BOOLEAN
    /\ owed \in BOOLEAN
    /\ shared \in Remotes \cup {NoRemote}
    /\ phase \in {"idle", "begun", "read"}
    /\ covers \in BOOLEAN
    /\ polled \in Remotes \cup {NoRemote}
    /\ done \in BOOLEAN
    /\ seen \in Remotes \cup {NoRemote}
    /\ taken \in Titles
    /\ waiting \in Titles
    /\ pending \in BOOLEAN

FInit ==
    /\ Init
    /\ fg = NoRemote /\ prog = "" /\ titled = FALSE /\ owed = FALSE
    /\ shared = NoRemote /\ phase = "idle" /\ covers = FALSE /\ polled = NoRemote /\ done = FALSE
    /\ seen = NoRemote /\ taken = "" /\ waiting = "" /\ pending = FALSE

\* The environment.
SshStart(r) ==
    /\ fg = NoRemote
    /\ ~titled \/ remote = NoRemote          \* after a session that set a title, the next starts once the tab saw
                                            \* it end
    /\ fg' = r
    /\ titled' = FALSE
    /\ UNCHANGED <<prog, owed, labelVars, pollVars, frameVars>>

SshEnd ==
    /\ fg # NoRemote
    /\ ~titled \/ remote = fg                \* a session that set a title lasts until the tab names its remote
    /\ fg' = NoRemote
    /\ UNCHANGED <<prog, titled, owed, labelVars, pollVars, frameVars>>

SetTitle(t) ==
    /\ t # prog
    /\ IF fg = NoRemote THEN t \in LocalTitles ELSE t \in RemoteTitles
    /\ prog' = t
    /\ titled' = (titled \/ fg # NoRemote)
    /\ owed' = (t \in RemoteTitles)
    /\ UNCHANGED <<fg, labelVars, pollVars, frameVars>>

Env == (\E r \in Remotes : SshStart(r)) \/ SshEnd \/ (\E t \in Titles : SetTitle(t))

\* The poll thread (terminals.cpp run): a round begins with the asks so far (covers), reads, and commits
\* (commitPollForeground, titleRoundDone).
PollBegin ==
    /\ phase = "idle"
    /\ phase' = "begun"
    /\ covers' = (pending /\ ~done)
    /\ UNCHANGED <<polled, shared, done, labelVars, envVars, owed, frameVars>>

PollRead ==
    /\ phase = "begun"
    /\ phase' = "read"
    /\ polled' = fg
    /\ UNCHANGED <<covers, shared, done, labelVars, envVars, owed, frameVars>>

PollCommit ==
    /\ phase = "read"
    /\ phase' = "idle"
    /\ shared' = polled
    /\ done' = (done \/ covers)
    /\ covers' = FALSE
    /\ polled' = NoRemote
    /\ UNCHANGED <<labelVars, envVars, owed, frameVars>>

Poll == PollBegin \/ PollRead \/ PollCommit

\* A title the remote side set that the label has not taken.
Owed == owed \/ (pending /\ waiting \in RemoteTitles)

\* The frame thread (terminals.cpp take and observe): the committed foreground, then waitTitle, then TabLabel::observe
\* with the title taken. A new ask (free: no title waits now) clears the round state of the last one.
Frame(late) ==
    LET took == pending /\ done
        tk == IF took THEN waiting ELSE taken
        free == ~pending \/ took
        ask == free /\ prog # tk
    IN /\ (Owed /\ masking /\ tail /\ remote = NoRemote) => ~late
       /\ seen' = shared
       /\ taken' = tk
       /\ pending' = IF free THEN ask ELSE TRUE
       /\ waiting' = IF ask THEN prog ELSE IF free THEN "" ELSE waiting
       /\ done' = IF free THEN FALSE ELSE done
       /\ covers' = IF free THEN FALSE ELSE covers
       /\ owed' = (owed /\ ~ask)
       /\ Observe(shared, tk, late)
       /\ UNCHANGED <<envVars, shared, phase, polled>>

FNext == Env \/ Poll \/ \E late \in BOOLEAN : Frame(late)

FSpec == FInit /\ [][FNext]_fvars

\* Polls and frames keep coming; the environment may stop.
FairSpec == FSpec /\ WF_fvars(PollBegin) /\ WF_fvars(PollRead) /\ WF_fvars(PollCommit)
                  /\ WF_fvars(\E late \in BOOLEAN : Frame(late))

(***************************************************************************)
(* Properties.                                                             *)
(***************************************************************************)

\* The label to return to is only ever the shell's own title, never one ssh's remote side set.
BeforeIsLocal == before \in LocalTitles

\* A title waits only for a round, never for good: with polls and frames coming, each one that waits is taken.
TitleTaken == \A t \in Titles : (pending /\ waiting = t) ~> (taken = t)

=============================================================================
