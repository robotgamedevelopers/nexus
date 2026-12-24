---------------------------- MODULE HookHandover ----------------------------
(***************************************************************************)
(* One hook's mail from nova-bus's --exec helper to the engine loop and   *)
(* back (app/engine/outside_bus_port.h, roadmap row 6.1 t-sp-bridge):     *)
(* three parties, a private directory and a named pipe.                   *)
(*                                                                         *)
(* The outside bus's hook runs a helper for its oldest message, one at a  *)
(* time; msg numbers the helpers. A helper writes its message in a        *)
(* directory of its own (half, then whole), puts it in place by a rename, *)
(* and reads one word; it exits yes only on the word yes. nova-bus may    *)
(* cut it anywhere, and then runs the next.                                *)
(*                                                                         *)
(* The worker looks now and then: what is in place and was not read it    *)
(* reads (got) and gives to the loop, dropping the one before, whose      *)
(* helper has ended; and it does what the loop asked of got: keep it in a *)
(* file, which may fail, or say the answer. The loop answers yes only     *)
(* once the message is taken: by the bus, or kept.                         *)
(*                                                                         *)
(* Mode "ok" is the code. The reversed witnesses, each refused:           *)
(*   readpart      a directory not yet in place is read                   *)
(*   answeratonce  the helper is told yes once its message is read        *)
(*   keepunkept    a keep that failed is said to have been done           *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS MaxMsg, Mode

ASSUME Mode \in {"ok", "readpart", "answeratonce", "keepunkept"}

VARIABLES msg,      \* the helper that runs, or ran last (0: none yet)
          helper,   \* it: "none", "half", "whole" (written), "placed" (reads its pipe), "yes", "no", "cut"
          placed,   \* messages in place that the worker has not read
          got,      \* the message the worker read last (0: none)
          full,     \* every message read was whole
          want,     \* what the loop asked of got that the worker has not done: "none", "keep", "yes", "no"
          state,    \* got, to the loop: "none", "given", "asked" (to keep), "kept", "unkept", "answered"
          said,     \* the word in got's pipe: "none", "yes", "no"
          taken,    \* messages the loop took: the bus has them, or it was told they are kept
          filed,    \* those it was told are kept
          disk,     \* messages in a file
          dropped   \* messages whose helper exited yes: the outside bus holds them no more

vars == <<msg, helper, placed, got, full, want, state, said, taken, filed, disk, dropped>>

TypeOK ==
    /\ msg \in 0..MaxMsg /\ got \in 0..msg /\ placed \subseteq 1..msg
    /\ helper \in {"none", "half", "whole", "placed", "yes", "no", "cut"}
    /\ full \in BOOLEAN
    /\ want \in {"none", "keep", "yes", "no"}
    /\ state \in {"none", "given", "asked", "kept", "unkept", "answered"}
    /\ said \in {"none", "yes", "no"}
    /\ taken \subseteq 1..MaxMsg /\ filed \subseteq 1..MaxMsg /\ disk \subseteq 1..MaxMsg /\ dropped \subseteq 1..MaxMsg

Init ==
    /\ msg = 0 /\ helper = "none" /\ placed = {} /\ got = 0 /\ full = TRUE /\ want = "none" /\ state = "none"
    /\ said = "none" /\ taken = {} /\ filed = {} /\ disk = {} /\ dropped = {}

theirs == <<msg, helper, placed>>
ours == <<got, full, want, state, said, taken, filed, disk>>

\* The helper's steps.
Runs ==
    /\ helper \in {"none", "yes", "no", "cut"} /\ msg < MaxMsg
    /\ msg' = msg + 1 /\ helper' = "half"
    /\ UNCHANGED <<placed, dropped>> /\ UNCHANGED ours
Writes == helper = "half" /\ helper' = "whole" /\ UNCHANGED <<msg, placed, dropped>> /\ UNCHANGED ours
Places ==
    /\ helper = "whole" /\ helper' = "placed" /\ placed' = placed \cup {msg}
    /\ UNCHANGED <<msg, dropped>> /\ UNCHANGED ours
Cut == helper \in {"half", "whole", "placed"} /\ helper' = "cut" /\ UNCHANGED <<msg, placed, dropped>> /\ UNCHANGED ours
Reads ==
    /\ helper = "placed" /\ got = msg /\ said # "none"
    /\ helper' = said
    /\ dropped' = IF said = "yes" THEN dropped \cup {msg} ELSE dropped
    /\ UNCHANGED <<msg, placed>> /\ UNCHANGED ours

\* The worker reads what is in place.
TakesIn(m) ==
    /\ m \in placed \/ (Mode = "readpart" /\ m = msg /\ helper \in {"half", "whole"} /\ got # m)
    /\ got' = m /\ placed' = placed \ {m}
    /\ full' = (full /\ (m \in placed \/ helper = "whole"))
    /\ want' = "none" /\ state' = "given"
    /\ said' = IF Mode = "answeratonce" THEN "yes" ELSE "none"
    /\ UNCHANGED <<msg, helper, taken, filed, disk, dropped>>

\* The worker does what it was asked.
Keeps(ok) ==
    /\ want = "keep" /\ want' = "none"
    /\ disk' = IF ok THEN disk \cup {got} ELSE disk
    /\ state' = IF ok \/ Mode = "keepunkept" THEN "kept" ELSE "unkept"
    /\ UNCHANGED <<got, full, said, taken, filed, dropped>> /\ UNCHANGED theirs
Says ==
    /\ want \in {"yes", "no"} /\ want' = "none"
    /\ said' = IF said = "none" THEN want ELSE said
    /\ UNCHANGED <<got, full, state, taken, filed, disk, dropped>> /\ UNCHANGED theirs

\* The loop's: got is taken by the bus, withheld, or to be kept; and once kept it is answered yes.
Answers(yes, kept) ==
    /\ state' = "answered" /\ want' = (IF yes THEN "yes" ELSE "no")
    /\ taken' = IF yes THEN taken \cup {got} ELSE taken
    /\ filed' = IF kept THEN filed \cup {got} ELSE filed
Loop ==
    /\ \/ /\ state = "given"
          /\ \/ Answers(TRUE, FALSE) \/ Answers(FALSE, FALSE)
             \/ state' = "asked" /\ want' = "keep" /\ UNCHANGED <<taken, filed>>
       \/ state = "kept" /\ Answers(TRUE, TRUE)
       \/ state = "unkept" /\ Answers(FALSE, FALSE)
    /\ UNCHANGED <<got, full, said, disk, dropped>> /\ UNCHANGED theirs

Next == Runs \/ Writes \/ Places \/ Cut \/ Reads \/ (\E m \in 1..MaxMsg : TakesIn(m)) \/ (\E ok \in BOOLEAN : Keeps(ok))
        \/ Says \/ Loop

Spec == Init /\ [][Next]_vars

\* Nothing half written is ever given.
NothingHalfGiven == full
\* The outside bus drops a message only once this server has taken it.
YesOnlyWhenTaken == dropped \subseteq taken
\* What the loop was told is kept is on disk.
KeptIsOnDisk == filed \subseteq disk
=============================================================================
