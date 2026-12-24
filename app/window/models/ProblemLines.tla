---------------------------- MODULE ProblemLines ----------------------------
(* The window's own line, per conversation (app/window/problem_lines.h, WindowShell), from v1.0.80's                     *)
(* models/ProblemLines.tla. Each tab here shows one conversation.                                                        *)
(*                                                                                                                       *)
(* The person selects a tab (Select). A key of his in the tab in front (Key) takes its line away and may then write one:  *)
(* a command that is wrong, a prompt that is refused. Something with no press writes one for any tab (WriteFor: an upload *)
(* that failed, a server that refused), and a command that waited goes with no press either (SendBehind), which is no     *)
(* reason to take a line away. A tab goes, and its line with it (Close).                                                  *)
(*                                                                                                                       *)
(*   held     each tab's line as the code has it, "" for none                                                            *)
(*   written  a ghost: the last line written for each tab since the person's last key there                               *)
(*                                                                                                                       *)
(*   DrawnIsOwn  the line drawn is one written for the tab in front                                                       *)
(*   NoneLost    a line stands until the person's next key in its tab, and not after it                                   *)
(*   OnlyOpen    nothing is held for a tab that does not stand                                                            *)
EXTENDS Naturals

CONSTANTS Tabs, Texts, Bug      \* "none", or the fault a witness plants

None == ""
ASSUME None \notin Texts
Text == Texts \cup {None}

VARIABLES open, showing, held, written
vars == <<open, showing, held, written>>

TypeOK == open \subseteq Tabs /\ showing \in open /\ held \in [Tabs -> Text] /\ written \in [Tabs -> Text]

Init == open = Tabs /\ showing \in Tabs /\ held = [t \in Tabs |-> None] /\ written = held

Select(t) ==
    /\ t \in open
    /\ showing' = t
    /\ held' = (IF Bug = "global" /\ t # showing THEN [held EXCEPT ![t] = held[showing], ![showing] = None] ELSE held)
    /\ UNCHANGED <<open, written>>

Key(x) ==
    /\ held' = [held EXCEPT ![showing] = IF Bug = "sticks" /\ x = None THEN @ ELSE x]
    /\ written' = [written EXCEPT ![showing] = x]
    /\ UNCHANGED <<open, showing>>

WriteFor(t, x) ==
    /\ t \in open /\ x \in Texts
    /\ held' = [held EXCEPT ![t] = x]
    /\ written' = [written EXCEPT ![t] = x]
    /\ UNCHANGED <<open, showing>>

SendBehind(t) ==
    /\ t \in open
    /\ held' = (IF Bug = "send" THEN [held EXCEPT ![t] = None] ELSE held)
    /\ UNCHANGED <<open, showing, written>>

Close(t) ==
    /\ t \in open /\ t # showing
    /\ open' = open \ {t}
    /\ held' = [held EXCEPT ![t] = None]
    /\ written' = [written EXCEPT ![t] = None]
    /\ UNCHANGED showing

Next ==
    \/ \E t \in Tabs : Select(t) \/ SendBehind(t) \/ Close(t)
    \/ \E x \in Text : Key(x)
    \/ \E t \in Tabs, x \in Texts : WriteFor(t, x)

Spec == Init /\ [][Next]_vars

DrawnIsOwn == held[showing] # None => held[showing] = written[showing]
NoneLost == \A t \in open : held[t] = written[t]
OnlyOpen == \A t \in Tabs \ open : held[t] = None
=============================================================================
