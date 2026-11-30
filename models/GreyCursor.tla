----------------------------- MODULE GreyCursor -----------------------------
(***************************************************************************)
(* Grey means stopped (Glenn, 2026-11-30: "It's vitally important that I  *)
(* can trust the grey prompt literally means 'This AI is stopped and       *)
(* waiting for input'"). One session's state cursor end to end: what the   *)
(* server says the AI is doing (src/server/supervisor.cpp                  *)
(* Supervisor::shownActivity: activity, red after an errored turn),      *)
(* what the window holds of it over the link                              *)
(* (src/sync/client.cpp cursorFrom), and how the window draws it           *)
(* (src/cursor.cpp cursorLook, src/view.cpp).                              *)
(*                                                                         *)
(* The server's half is the part of the supervisor's state the activity   *)
(* reads: a turn open (open), a prompt of the person's waiting (waiting),  *)
(* interrupted work saved to go on (cont: the continuation prompt), that  *)
(* work held for the person's choice at a model limit (limit:            *)
(* modelLimitPending, LimitChoice.tla), the last turn's error (errored:    *)
(* turnErrored, in memory only, gone at a restart) and a driver starting  *)
(* (starting). Supervisor.tla has the rest of the supervisor; it never    *)
(* reaches a limit, which is why this module has the limit.               *)
(*                                                                         *)
(* The window's half: heard, the activity in the newest state the window  *)
(* applied ("none" before any state has held the session), and link: live *)
(* (heard just now), quiet (not heard for less than kQuietMs, 6 s: mosh's *)
(* heartbeat is every 3 s) or lost (not heard for kQuietMs, or not        *)
(* connected). heardStopped is a ghost: the server was stopped, with       *)
(* nothing pending, when the window last heard it.                         *)
(*                                                                         *)
(* The looks: "grey" (the solid prompt-grey cell), "pulse" (the strip),   *)
(* "red", "outline" (the hollow cell, where grey stands) and "none".      *)
(*                                                                         *)
(* Two bugs this module reproduces as reversed witnesses (witnesses/):    *)
(*   WGreyLimitIdle  work held behind a model limit showed idle once the  *)
(*                   turn's error was forgotten (a restart): grey with     *)
(*                   work pending. IdleMeansStopped rejects it.            *)
(*   WGreyLostSolid  a lost link drew the solid grey cell idle draws, so  *)
(*                   "nexus does not know" read as "stopped" (Aurora,       *)
(*                   2026-11-30 08:40). GreyMeansStopped rejects it.        *)
(***************************************************************************)
EXTENDS Naturals

Activities == {"idle", "busy", "working", "down"}
Looks == {"grey", "pulse", "red", "outline", "none"}

VARIABLES open, waiting, cont, limit, errored, starting, heard, link, heardStopped

server == <<open, waiting, cont, limit, errored, starting>>
client == <<heard, link, heardStopped>>
vars == <<open, waiting, cont, limit, errored, starting, heard, link, heardStopped>>

TypeOK ==
    /\ open \in BOOLEAN /\ waiting \in BOOLEAN /\ cont \in BOOLEAN /\ limit \in BOOLEAN
    /\ errored \in BOOLEAN /\ starting \in BOOLEAN
    /\ heard \in Activities \cup {"none"} /\ link \in {"live", "quiet", "lost"} /\ heardStopped \in BOOLEAN
    /\ limit => cont
    /\ starting => ~open

\* Stopped, with nothing pending: no turn open or about to begin, no prompt waiting, no interrupted work saved.
Stopped == ~open /\ ~waiting /\ ~cont /\ ~limit /\ ~starting

\* The activity the server shows (Supervisor::shownActivity: activity, with red for a turn that ended in an error). "fixed": work held behind a model limit is down (red), restart or not.
\* "limit-idle": the server before it, which let that work fall through to idle once the error was forgotten.
ActivityWith(mode, o, w, c, l, e, st) ==
    IF o \/ st \/ ((w \/ c) /\ ~l) THEN "busy"
    ELSE IF l /\ mode = "fixed" THEN "down"
    ELSE IF e THEN "down"
    ELSE "idle"
ActivityIn(mode) == ActivityWith(mode, open, waiting, cont, limit, errored, starting)

\* The cursor the window draws from what it holds (sync::cursorFrom): lost while the link is lost or no state holds the
\* session; else what it last heard, which a quiet link keeps.
CursorOf(h, k) == IF k = "lost" \/ h = "none" THEN "lost" ELSE h

\* Its look (cursorLook). "fixed": lost is the hollow outline. "lost-solid": the window before it, which drew lost as
\* a solid grey cell, the idle square.
LookWith(mode, c) ==
    CASE c = "idle" -> "grey"
      [] c \in {"busy", "working"} -> "pulse"
      [] c = "down" -> "red"
      [] c = "lost" -> IF mode = "fixed" THEN "outline" ELSE "grey"
      [] OTHER -> "none"
LookIn(mode) == LookWith(mode, CursorOf(heard, link))

Init ==
    /\ open = FALSE /\ waiting = FALSE /\ cont = FALSE /\ limit = FALSE /\ errored = FALSE /\ starting = FALSE
    /\ heard = "none" /\ link = "lost" /\ heardStopped = FALSE

\* ---- The server (one call of the supervisor's each) ----

\* The person's prompt waits: for a driver starting, behind an open turn, or behind held work. One may start a driver.
Prompt ==
    /\ waiting' = TRUE
    /\ starting' \in IF open \/ limit THEN {starting} ELSE {starting, TRUE}
    /\ UNCHANGED <<open, cont, limit, errored>> /\ UNCHANGED client

\* The person's prompt to an idle driver with nothing ahead of it: written at once, the next turn.
PromptSent ==
    /\ ~open /\ ~waiting /\ ~cont /\ ~starting
    /\ open' = TRUE /\ errored' = FALSE
    /\ UNCHANGED <<waiting, cont, limit, starting>> /\ UNCHANGED client

\* A driver starts for what waits (Supervisor::startDriver), or one ends with nothing open (it exited, or was ended).
Lifecycle ==
    /\ ~open
    /\ \/ ~starting /\ (waiting \/ cont) /\ ~limit /\ starting' = TRUE
       \/ starting /\ starting' = FALSE
    /\ UNCHANGED <<open, waiting, cont, limit, errored>> /\ UNCHANGED client

\* The driver says hello, or a turn ends, and the next is written: the saved interrupted work first, else the oldest
\* waiting prompt (more may wait). The saved work stays saved until its turn ends.
Send ==
    /\ ~open /\ ~limit /\ (cont \/ waiting)
    /\ open' = TRUE /\ errored' = FALSE /\ starting' = FALSE
    /\ IF cont THEN UNCHANGED waiting ELSE waiting' \in BOOLEAN
    /\ UNCHANGED <<cont, limit>> /\ UNCHANGED client

\* An error for the open turn (not a limit): the turn goes on to its done, and shows red after it.
Error ==
    /\ open /\ errored' = TRUE
    /\ UNCHANGED <<open, waiting, cont, limit, starting>> /\ UNCHANGED client

\* The open turn's done (or a stop's): the saved work, if it was this turn's, is done; the next waiting prompt may be
\* written at once.
Done ==
    /\ open /\ cont' = FALSE
    /\ \/ open' = FALSE /\ UNCHANGED <<waiting, errored>>
       \/ waiting /\ open' = TRUE /\ waiting' \in BOOLEAN /\ errored' = FALSE
    /\ UNCHANGED <<limit, starting>> /\ UNCHANGED client

\* The open turn reaches a model limit: it is saved, held for the person's choice, and its driver ended.
ModelLimit ==
    /\ open /\ ~limit
    /\ open' = FALSE /\ cont' = TRUE /\ limit' = TRUE /\ errored' = TRUE
    /\ UNCHANGED <<waiting, starting>> /\ UNCHANGED client

\* The person chooses (another account, or the fallback model): the saved work goes on.
Choose ==
    /\ limit /\ limit' = FALSE
    /\ starting' \in {starting, TRUE}
    /\ UNCHANGED <<open, waiting, cont, errored>> /\ UNCHANGED client

\* The person's stop with no turn open: the saved work is dropped (and its hold), or a starting turn's prompt.
Stop ==
    /\ ~open
    /\ \/ cont /\ cont' = FALSE /\ limit' = FALSE /\ UNCHANGED waiting
          /\ starting' \in IF waiting THEN {starting, TRUE} ELSE {starting}
       \/ ~cont /\ starting /\ waiting /\ waiting' \in BOOLEAN /\ UNCHANGED <<cont, limit, starting>>
    /\ UNCHANGED <<open, errored>> /\ UNCHANGED client

\* The server restarts: the open turn is cut (and its saved work with it), and the AI, at work when it stopped, is
\* told to go on: a prompt of its own waits, first (Supervisor's constructor, kInterruptedPrompt); what is durable
\* stays; the error, kept in memory only, is forgotten; a driver may start for what waits.
Restart ==
    /\ errored' = FALSE
    /\ IF open THEN open' = FALSE /\ cont' = FALSE /\ limit' = FALSE /\ waiting' = TRUE
               ELSE UNCHANGED <<open, cont, limit, waiting>>
    /\ starting' \in IF (waiting' \/ cont') /\ ~limit' THEN {FALSE, TRUE} ELSE {FALSE}
    /\ UNCHANGED client

\* ---- The link and the window ----

\* The window hears the server's state: what it shows, as the server shows it.
HearWith(mode) ==
    /\ link' = "live" /\ heard' = ActivityIn(mode) /\ heardStopped' = Stopped
    /\ UNCHANGED server

\* Not heard for a while, less than kQuietMs; or for kQuietMs, or the link ended: lost.
Quiet == link = "live" /\ link' = "quiet" /\ UNCHANGED server /\ UNCHANGED <<heard, heardStopped>>
Lose == link # "lost" /\ link' = "lost" /\ UNCHANGED server /\ UNCHANGED <<heard, heardStopped>>

ServerNext == Prompt \/ PromptSent \/ Lifecycle \/ Send \/ Error \/ Done \/ ModelLimit \/ Choose \/ Stop \/ Restart
NextWith(mode) == ServerNext \/ HearWith(mode) \/ Quiet \/ Lose

Spec == Init /\ [][NextWith("fixed")]_vars

\* ---- Properties ----

\* The server shows idle only when the AI is stopped with nothing pending: no turn, no prompt waiting, no driver
\* starting, and no interrupted work, held at a model limit or not.
IdleMeansStoppedWith(mode) == ActivityIn(mode) = "idle" => Stopped
IdleMeansStopped == IdleMeansStoppedWith("fixed")

\* The window draws the solid grey cell only while it hears the server (never on a lost link, never before any state)
\* and the server was stopped, with nothing pending, when it last heard it.
GreyMeansStoppedWith(mode) ==
    LookWith(mode, CursorOf(heard, link)) = "grey" => link # "lost" /\ heard = "idle" /\ heardStopped
GreyMeansStopped == GreyMeansStoppedWith("fixed")

\* Lost has its own look: the hollow outline, never grey, never the pulse.
LostIsOutline == CursorOf(heard, link) = "lost" => LookIn("fixed") = "outline"

\* A link only briefly quiet keeps what the window last heard: a working AI stays blue until the link is lost.
QuietKeepsState == link = "quiet" /\ heard # "none" => CursorOf(heard, link) = heard
QuietKeepsBlue == link = "quiet" /\ heard \in {"busy", "working"} => LookIn("fixed") = "pulse"

\* What the window holds is what the server showed when heard (Hear is atomic here).
HeardIsServers == link = "live" /\ heard # "none" => heard \in Activities

\* Every look is one of the five.
LookTyped == LookIn("fixed") \in Looks

=============================================================================
