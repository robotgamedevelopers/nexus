----------------------------- MODULE CoreOpening -----------------------------
(* The start of one good build whose server's store opens slowly (core/supervisor/peer.cpp ProcessPeer::pump,
   supervisor.h CheckState::waits_from_ms, app/engine/opening_notice.h). The server says hello, then once a tick that it
   opens, until it is ready, for any time up to MaxOpen; its open may instead be refused, and is tried again. The window is
   ready at once, says two things to its server, and answers core's beat once a tick into a connection with room for Cap.
   CoreSupervisor.tla takes from here that a healthy build is never judged for a slow or a refused open.

   Checked: the build is never judged and the window never gives core up (NeverJudged); what the window said reaches the
   server whole and in order (InOrder); and it comes up (ComesUp).
   Witnesses: "unread", core reads nothing from the window until the server is ready; "fixedtime", core's time runs from the
   start; "refusedisfailed", a refusal is a failed start. *)
EXTENDS Naturals, Sequences

CONSTANTS Mode, Cap, Limit, MaxOpen, MaxRefusals
ASSUME Mode \in {"core", "unread", "fixedtime", "refusedisfailed"}

VARIABLES
    server,    \* "opening" or "ready"
    took,      \* ticks this open has taken
    said,      \* it said in this tick that it opens
    note,      \* and core has not read that yet
    silent,    \* ticks since core last heard it, or since the start
    stepped,   \* core has had a step in this tick (it has many)
    buf,       \* the window's connection to core: 0 an answer to a beat, 1 and 2 what it says to its server
    sent,      \* how many of those two it has said
    window,    \* "up", or "gaveup": its connection was full when it answered
    kept,      \* core keeps these for the server
    got,       \* the server has these
    refusals,
    verdict    \* "none", or "failed": core judged the build

vars == <<server, took, said, note, silent, stepped, buf, sent, window, kept, got, refusals, verdict>>

Words == <<1, 2>>
Reads == Mode # "unread" \/ server = "ready"

Init ==
    /\ server = "opening" /\ took = 0 /\ said = FALSE /\ note = FALSE /\ silent = 0 /\ stepped = FALSE
    /\ buf = <<>> /\ sent = 0 /\ window = "up" /\ kept = <<>> /\ got = <<>>
    /\ refusals = 0 /\ verdict = "none"

Up == verdict = "none" /\ window = "up"

\* The notice's own thread, whatever the open does.
Say ==
    /\ Up /\ server = "opening" /\ ~said
    /\ said' = TRUE /\ note' = TRUE
    /\ UNCHANGED <<server, took, silent, stepped, buf, sent, window, kept, got, refusals, verdict>>

WindowSpeaks ==
    /\ Up /\ sent < 2 /\ Len(buf) < Cap
    /\ sent' = sent + 1 /\ buf' = Append(buf, sent + 1)
    /\ UNCHANGED <<server, took, said, note, silent, stepped, window, kept, got, refusals, verdict>>

CoreStep ==
    /\ Up
    /\ note \/ ~stepped \/ (Reads /\ buf # <<>>) \/ (server = "ready" /\ kept # <<>>)
    /\ stepped' = TRUE /\ note' = FALSE
    /\ LET quiet == IF note /\ Mode # "fixedtime" THEN 0 ELSE silent
           words == kept \o SelectSeq(buf, LAMBDA m : m # 0)
       IN /\ silent' = quiet
          /\ verdict' = IF server = "opening" /\ quiet >= Limit THEN "failed" ELSE "none"
          /\ IF ~Reads THEN UNCHANGED <<buf, kept, got>>
             ELSE /\ buf' = <<>>
                  /\ kept' = IF server = "ready" THEN <<>> ELSE words
                  /\ got' = IF server = "ready" THEN got \o words ELSE got
    /\ UNCHANGED <<server, took, said, sent, window, refusals>>

\* A second goes by: core beat the window, which answers.
Tick ==
    /\ Up /\ server = "opening" /\ said /\ stepped /\ took < MaxOpen
    /\ took' = took + 1 /\ silent' = silent + 1 /\ said' = FALSE /\ stepped' = FALSE
    /\ IF Len(buf) < Cap THEN buf' = Append(buf, 0) /\ window' = window
                         ELSE buf' = buf /\ window' = "gaveup"
    /\ UNCHANGED <<server, note, sent, kept, got, refusals, verdict>>

Opened ==
    /\ Up /\ server = "opening"
    /\ server' = "ready"
    /\ UNCHANGED <<took, said, note, silent, stepped, buf, sent, window, kept, got, refusals, verdict>>

\* Both sides are ended, and after the wait both are started again.
Refused ==
    /\ Up /\ server = "opening" /\ refusals < MaxRefusals
    /\ refusals' = refusals + 1
    /\ verdict' = IF Mode = "refusedisfailed" THEN "failed" ELSE "none"
    /\ took' = 0 /\ said' = FALSE /\ note' = FALSE /\ silent' = 0 /\ stepped' = FALSE
    /\ buf' = <<>> /\ sent' = 0 /\ kept' = <<>> /\ got' = <<>>
    /\ UNCHANGED <<server, window>>

Done ==
    /\ server = "ready" /\ got = Words
    /\ UNCHANGED vars

Next == Say \/ WindowSpeaks \/ CoreStep \/ Tick \/ Opened \/ Refused \/ Done

Spec == Init /\ [][Next]_vars
        /\ WF_vars(Say) /\ WF_vars(WindowSpeaks) /\ WF_vars(CoreStep) /\ WF_vars(Tick) /\ WF_vars(Opened)

TypeOK ==
    /\ server \in {"opening", "ready"} /\ took \in 0..MaxOpen /\ silent \in 0..MaxOpen
    /\ said \in BOOLEAN /\ note \in BOOLEAN /\ stepped \in BOOLEAN
    /\ Len(buf) <= Cap /\ sent \in 0..2 /\ refusals \in 0..MaxRefusals
    /\ window \in {"up", "gaveup"} /\ verdict \in {"none", "failed"}

NeverJudged == verdict = "none" /\ window = "up"
InOrder == got = SubSeq(Words, 1, Len(got))
ComesUp == <>(server = "ready" /\ got = Words)
=============================================================================
