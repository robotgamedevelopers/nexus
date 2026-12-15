----------------------------- MODULE PressedLook -----------------------------
(***************************************************************************)
(* What a press shows ahead of the server (Glenn, 2026-12-02: "everything   *)
(* driven by the user from input, must have immediate change (visuals,     *)
(* sounds...)"), and what it may never show: grey (Glenn, 2026-11-30:      *)
(* "It's vitally important that I can trust the grey prompt literally      *)
(* means 'This AI is stopped and waiting for input'"; GreyCursor.tla).     *)
(*                                                                         *)
(* One AI tab and its session, from the window's side (src/frame_host.cpp *)
(* submit, FrameHost::cursorShown, FrameHost::settlePressed, View::goal).  *)
(* The window presses: a prompt sent ("send"), a goal set with             *)
(* `/goal <text>` ("goal"), a stop ("stop"); each is an action on the link *)
(* (acts), numbered from 1, which the server applies in order (applied).   *)
(* A send or a goal pressed is a sent bubble (outgoing, View::outgoing)    *)
(* until the window hears a state that applied it; a goal pressed is also  *)
(* the goal the tab shows (pgoal, FrameHost::pressedGoals_) until the      *)
(* window hears the server hold it, refuse it (an answer after the press:  *)
(* pans, the answers heard at the press), or leave the AI not at work      *)
(* without it.                                                             *)
(*                                                                         *)
(* The server's half: whether the AI is at work (sTurn), its goal (sGoal), *)
(* the actions it applied (applied), and the answers it gave (answers: a   *)
(* refusal, a goal not taken). The window's: the newest state it heard     *)
(* (hTurn, hGoal, hApplied, hAnswers), and what it pressed.                *)
(*                                                                         *)
(* The looks: "pulse" (the AI at work: the strip) and "grey" (the idle     *)
(* cell). A press may show the pulse ahead of the server, never grey.      *)
(*                                                                         *)
(* Fault, for the reversed witnesses (witnesses/WPressed*.cfg):            *)
(*   "stop-grey"   the first version of PR 721: a stop pressed showed the  *)
(*                 idle cell at once, ahead of the server, while the       *)
(*                 server still showed the AI at work. GreyFromServerIdle  *)
(*                 rejects it.                                             *)
(*   "goal-sticky" a pressed goal kept past the server's refusal.          *)
(*                 GoalClears rejects it.                                  *)
(*   "send-stays"  a sent bubble (and its pulse) kept after the server's   *)
(*                 state holds it. PressEndsWhenHeld rejects it.           *)
(*   "pending-grey" a new session's page shows the server's look of the    *)
(*                 session it showed (grey when that one is idle).         *)
(*                 PendingIsActive rejects it.                             *)
(*   "pending-stays" the loading look kept after the window heard the      *)
(*                 create answered. PendingEndsWhenHeard rejects it.       *)
(*                                                                         *)
(* Command-N ("new", Glenn, 2026-12-04: "Please always go to activity of  *)
(* the AI in the knight rider pip while you are loading that AI in the new *)
(* session. always flashing like active. otherwise, seems like not        *)
(* working, doing anything."): the create is an action like the others;   *)
(* from the press until the window hears a state that answered it (made   *)
(* the session or refused it) the tab shows the AI at work (pending, the  *)
(* create's number; Mirror::pending in FrameHost::cursorShown). Made, the  *)
(* tab shows the new session, whose turn the server reports as it is, and *)
(* its look is the server's from then on. Here Command-N is pressed only  *)
(* with nothing else of the window's outstanding, and nothing is pressed  *)
(* on the new page (what is entered there is TabSessions.tla's Type).     *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS MaxAct, MaxAns, Fault

Goals == {"g1", "g2"}
Kinds == {"send", "goal", "stop", "new"}
NoGoal == "none"

VARIABLES sTurn, sGoal, applied, answers, acts, hTurn, hGoal, hApplied, hAnswers, outgoing, pgoal, pans, stopping,
          pending

server == <<sTurn, sGoal, applied, answers>>
window == <<hTurn, hGoal, hApplied, hAnswers, outgoing, pgoal, pans, stopping, pending>>
vars == <<sTurn, sGoal, applied, answers, acts, hTurn, hGoal, hApplied, hAnswers, outgoing, pgoal, pans, stopping,
          pending>>

Act == [kind : Kinds, text : Goals \cup {NoGoal}]

TypeOK ==
    /\ sTurn \in BOOLEAN /\ sGoal \in Goals \cup {NoGoal} /\ applied \in 0..MaxAct /\ answers \in 0..MaxAns
    /\ acts \in Seq(Act) /\ Len(acts) <= MaxAct /\ applied <= Len(acts)
    /\ hTurn \in BOOLEAN /\ hGoal \in Goals \cup {NoGoal} /\ hApplied \in 0..applied /\ hAnswers \in 0..answers
    /\ outgoing \subseteq 1..MaxAct /\ pgoal \in 0..MaxAct /\ pans \in 0..MaxAns /\ stopping \subseteq 1..MaxAct
    /\ pending \in 0..MaxAct

\* The cursor the server's state gives the window (sync::cursorOf), and the one it shows (FrameHost::cursorShown): a
\* send pressed and not yet held shows the AI at work over the server's idle; nothing a press does shows idle.
Served == IF hTurn THEN "busy" ELSE "idle"
Shown ==
    IF pending # 0 /\ Fault # "pending-grey" THEN "busy"
    ELSE IF Fault = "stop-grey" /\ stopping # {} /\ Served = "busy" THEN "idle"
    ELSE IF Served = "idle" /\ outgoing # {} THEN "busy"
    ELSE Served
Look == IF Shown = "idle" THEN "grey" ELSE "pulse"

\* The goal the tab shows (View::goal): the one pressed while it is pressed, else the server's.
Overlay == IF pgoal # 0 THEN acts[pgoal].text ELSE hGoal

Init ==
    /\ sTurn = FALSE /\ sGoal = NoGoal /\ applied = 0 /\ answers = 0 /\ acts = <<>>
    /\ hTurn = FALSE /\ hGoal = NoGoal /\ hApplied = 0 /\ hAnswers = 0
    /\ outgoing = {} /\ pgoal = 0 /\ pans = 0 /\ stopping = {} /\ pending = 0

\* ---- The person's presses (FrameHost's submit and stop, as View's keys call them) ----

PressSend ==
    /\ pending = 0
    /\ Len(acts) < MaxAct
    /\ acts' = Append(acts, [kind |-> "send", text |-> NoGoal])
    /\ outgoing' = outgoing \cup {Len(acts) + 1}
    /\ UNCHANGED <<pgoal, pans, stopping, hTurn, hGoal, hApplied, hAnswers, pending>> /\ UNCHANGED server

PressGoal(g) ==
    /\ pending = 0
    /\ Len(acts) < MaxAct
    /\ acts' = Append(acts, [kind |-> "goal", text |-> g])
    /\ outgoing' = outgoing \cup {Len(acts) + 1}
    /\ pgoal' = Len(acts) + 1 /\ pans' = hAnswers
    /\ UNCHANGED <<stopping, hTurn, hGoal, hApplied, hAnswers, pending>> /\ UNCHANGED server

\* A stop shows nothing of its own ahead of the server; the "stop-grey" fault is the version that did.
PressStop ==
    /\ pending = 0
    /\ Len(acts) < MaxAct
    /\ acts' = Append(acts, [kind |-> "stop", text |-> NoGoal])
    /\ stopping' = IF Fault = "stop-grey" THEN stopping \cup {Len(acts) + 1} ELSE stopping
    /\ UNCHANGED <<outgoing, pgoal, pans, hTurn, hGoal, hApplied, hAnswers, pending>> /\ UNCHANGED server

\* Command-N, with everything the window sent applied and heard: the create goes, and its page shows the AI at work.
PressNew ==
    /\ pending = 0 /\ Len(acts) < MaxAct
    /\ applied = Len(acts) /\ hApplied = applied /\ outgoing = {} /\ pgoal = 0 /\ stopping = {}
    /\ acts' = Append(acts, [kind |-> "new", text |-> NoGoal])
    /\ pending' = Len(acts) + 1
    /\ UNCHANGED <<outgoing, pgoal, pans, stopping, hTurn, hGoal, hApplied, hAnswers>> /\ UNCHANGED server

\* ---- The server (the hub applying each action in order, and the AI's own work) ----

\* One answer more (bounded by MaxAns: past it, nothing more is refused in this instance).
Answer == answers < MaxAns /\ answers' = answers + 1

\* The next action applied: a prompt or a goal taken (the AI at work; a text goal held at once, a native one later) or
\* refused (an answer saying why, nothing else); a stop taken (the turn stopping, still at work, or stopped).
Apply ==
    /\ applied < Len(acts)
    /\ applied' = applied + 1
    /\ LET a == acts[applied + 1] IN
       CASE a.kind = "send" ->
                \/ sTurn' = TRUE /\ UNCHANGED <<sGoal, answers>>
                \/ Answer /\ UNCHANGED <<sTurn, sGoal>>
         [] a.kind = "goal" ->
                \/ sTurn' = TRUE /\ sGoal' = a.text /\ UNCHANGED answers
                \/ sTurn' = TRUE /\ UNCHANGED <<sGoal, answers>>
                \/ Answer /\ UNCHANGED <<sTurn, sGoal>>
         [] a.kind = "new" ->     \* made: the tab's session is the new one, its turn as the server has it; or refused
                \/ sTurn' \in BOOLEAN /\ sGoal' = NoGoal /\ UNCHANGED answers
                \/ UNCHANGED <<sTurn, sGoal, answers>>
         [] OTHER -> sTurn' \in {sTurn, FALSE} /\ UNCHANGED <<sGoal, answers>>
    /\ UNCHANGED acts /\ UNCHANGED window

\* The turn ends; or new work starts (a queued prompt at a turn's end, a bus message).
TurnEnds == sTurn /\ sTurn' = FALSE /\ UNCHANGED <<sGoal, applied, answers, acts>> /\ UNCHANGED window
Work == ~sTurn /\ sTurn' = TRUE /\ UNCHANGED <<sGoal, applied, answers, acts>> /\ UNCHANGED window

\* A native goal's harness reports it held, or cleared (met), or did not take it (an answer).
GoalReport ==
    /\ \/ sGoal' \in Goals /\ UNCHANGED answers
       \/ sGoal' = NoGoal /\ UNCHANGED answers
       \/ Answer /\ UNCHANGED sGoal
    /\ UNCHANGED <<sTurn, applied, acts>> /\ UNCHANGED window

\* ---- The window hears a state (FrameHost::pollLink, then settlePressed) ----

\* A pressed goal ends once the state heard has applied it and holds it, or refused it, or left the AI not at work.
GoalEnds(t, g, ans, a) == pgoal # 0 /\ pgoal <= a /\ (g = acts[pgoal].text \/ ~t \/ ans > pans)

Hear ==
    /\ hTurn' = sTurn /\ hGoal' = sGoal /\ hApplied' = applied /\ hAnswers' = answers
    /\ outgoing' = IF Fault = "send-stays" THEN outgoing ELSE {x \in outgoing : x > applied}
    /\ pgoal' = IF GoalEnds(sTurn, sGoal, answers, applied) /\ ~(Fault = "goal-sticky" /\ answers > pans)
                   THEN 0 ELSE pgoal
    /\ pans' = IF pgoal' = 0 THEN 0 ELSE pans
    /\ stopping' = {x \in stopping : x > applied \/ sTurn}
    /\ pending' = IF pending # 0 /\ pending <= applied /\ Fault # "pending-stays" THEN 0 ELSE pending
    /\ UNCHANGED acts /\ UNCHANGED server

Next ==
    \/ PressSend \/ \E g \in Goals : PressGoal(g) \/ PressStop \/ PressNew
    \/ Apply \/ TurnEnds \/ Work \/ GoalReport
    \/ Hear

Spec == Init /\ [][Next]_vars

\* ---- Properties ----

\* Grey only from the server's idle: no press shows the idle cell ahead of the server (GreyCursor.tla GreyMeansStopped).
GreyFromServerIdle == Look = "grey" => ~hTurn

\* A send or a goal pressed and not yet held never shows grey: it shows the AI at work.
PressedIsNeverGrey == outgoing # {} => Look = "pulse"

\* The pressed look ends once the state heard holds the act: no sent bubble for an action the server applied.
PressEndsWhenHeld == \A x \in outgoing : x > hApplied

\* A pressed goal clears once the state heard refused it or left the AI not at work without it, and gives way to the
\* server's once that holds it.
GoalClears == ~GoalEnds(hTurn, hGoal, hAnswers, hApplied)

\* A new session's page shows the AI at work until the window hears its create answered, whatever the server says of
\* the session it showed; and no longer than that.
PendingIsActive == pending # 0 => Look = "pulse"
PendingEndsWhenHeard == pending # 0 => pending > hApplied

\* The pressed goal is a goal the person set, and shows as the overlay.
GoalShown == pgoal # 0 => acts[pgoal].kind = "goal" /\ Overlay = acts[pgoal].text

=============================================================================
