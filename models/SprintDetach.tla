----------------------------- MODULE SprintDetach -----------------------------
(***************************************************************************)
(* up and restore, run by the sprint helper in a runner of their own      *)
(* (tools/sprint/detach.go): one AI's runs of one verb, as their files in   *)
(* sprint-runs/ show them.                                                 *)
(*                                                                         *)
(*   run        none (no files), running (a pid that lives, no exit file),  *)
(*              ended (an exit file), gone (a pid that does not live, no    *)
(*              exit file: the runner was ended, as by a machine restart)  *)
(*   open       runs started whose end the AI has not been told            *)
(*   ends, told how many runs ended, and how many ends the AI was told     *)
(*   last       what the last call said: started and ended within its wait,*)
(*              started and running on, running, ended, gone               *)
(*                                                                         *)
(*   Call     a call of the verb: with no run, it starts one and waits;    *)
(*            otherwise it starts nothing and says how the run stands;     *)
(*            an ended or gone run is told once and its files go           *)
(*   End      the run ends (its runner writes the exit file)               *)
(*   Die      the runner is ended with no exit file                        *)
(*                                                                         *)
(* OneRunAtATime: never a second run of the verb while one is untold.     *)
(* EachEndToldOnce: the AI is told no end that did not happen, and none   *)
(* twice. ToldWhenItEnds: a run that ends within the call's wait is told  *)
(* in that call.                                                          *)
(***************************************************************************)
EXTENDS Naturals

CONSTANT MaxSteps

Said == {"none", "started-ended", "started-running", "running", "ended", "gone"}

VARIABLES run, open, ends, told, last, n

vars == <<run, open, ends, told, last, n>>

TypeOK ==
    /\ run \in {"none", "running", "ended", "gone"} /\ open \in 0..MaxSteps
    /\ ends \in 0..MaxSteps /\ told \in 0..MaxSteps /\ last \in Said /\ n \in 0..MaxSteps

Init == run = "none" /\ open = 0 /\ ends = 0 /\ told = 0 /\ last = "none" /\ n = 0

Step == n < MaxSteps /\ n' = n + 1

Call ==
    /\ Step
    /\ CASE run = "none" ->
              \/ /\ open' = open /\ ends' = ends + 1 /\ told' = told + 1 /\ run' = "none"
                 /\ last' = "started-ended"
              \/ /\ open' = open + 1 /\ run' = "running" /\ last' = "started-running"
                 /\ UNCHANGED <<ends, told>>
         [] run = "running" -> last' = "running" /\ UNCHANGED <<run, open, ends, told>>
         [] run = "ended" ->
              /\ run' = "none" /\ open' = open - 1 /\ told' = told + 1 /\ last' = "ended"
              /\ UNCHANGED ends
         [] run = "gone" ->
              /\ run' = "none" /\ open' = open - 1 /\ last' = "gone"
              /\ UNCHANGED <<ends, told>>

End ==
    /\ Step /\ run = "running" /\ run' = "ended" /\ ends' = ends + 1
    /\ last' = "none" /\ UNCHANGED <<open, told>>

Die ==
    /\ Step /\ run = "running" /\ run' = "gone"
    /\ last' = "none" /\ UNCHANGED <<open, ends, told>>

Next == Call \/ End \/ Die

Spec == Init /\ [][Next]_vars

OneRunAtATime == open <= 1 /\ (open = 1 <=> run # "none")

EachEndToldOnce == told <= ends /\ (run = "ended" => told < ends)

ToldWhenItEnds == last = "started-ended" => run = "none" /\ open = 0
=============================================================================
