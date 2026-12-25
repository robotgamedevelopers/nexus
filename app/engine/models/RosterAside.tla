----------------------------- MODULE RosterAside ---------------------------
(***************************************************************************)
(* Open keeps each roster entry or sets it aside. Admin is copied only     *)
(* from an explicit true on a kept entry. A set-aside name is not live.    *)
(*                                                                         *)
(* Mode "aside" is the code. Mode "promote" is the reversed witness: an    *)
(* entry that was set aside and said admin true makes "ada" admin even     *)
(* when ada's own entry did not.                                           *)
(*                                                                         *)
(* "ab" stands for the seat name "a.b". "recovery" and "ab" are bad seats.  *)
(* "claude" is set aside only when a non-harness name is also kept.        *)
(* A roster of only "claude" keeps claude.                                 *)
(***************************************************************************)
EXTENDS FiniteSets

CONSTANTS Mode

ASSUME Mode \in {"aside", "promote"}

Names == {"ada", "recovery", "ab", "claude", "pat"}

BadSeat(n) == n \in {"recovery", "ab"}
Harness(n) == n = "claude"

\* A harness name is set aside only while some other kept-eligible name is not a harness name.
AsideName(n, P) ==
  \/ BadSeat(n)
  \/ /\ Harness(n)
     /\ \E m \in P : ~BadSeat(m) /\ ~Harness(m)

AsideOf(P) == {n \in P : AsideName(n, P)}

\* promote borrows admin onto ada from any set-aside entry that said admin true.
LiveAdmin(P, A, asideHere, keptHere) ==
  LET own == {n \in keptHere : A[n]}
      stolen == Mode = "promote" /\ \E n \in asideHere : A[n]
      borrowed == IF stolen /\ "ada" \in keptHere /\ ~A["ada"] THEN {"ada"} ELSE {}
  IN own \union borrowed

VARIABLES
    present,
    sayAdmin,
    kept,
    aside,
    liveAdmin

vars == <<present, sayAdmin, kept, aside, liveAdmin>>

Init ==
  /\ present \in SUBSET Names
  /\ sayAdmin \in [Names -> BOOLEAN]
  /\ aside = AsideOf(present)
  /\ kept = present \ aside
  /\ liveAdmin = LiveAdmin(present, sayAdmin, aside, kept)

Next == UNCHANGED vars

Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ present \subseteq Names
  /\ sayAdmin \in [Names -> BOOLEAN]
  /\ kept \subseteq Names
  /\ aside \subseteq Names
  /\ liveAdmin \subseteq Names
  /\ kept \intersect aside = {}
  /\ kept \union aside = present
  /\ liveAdmin \subseteq kept

\* No seat is admin unless its own kept entry said admin true.
NoBorrowedAdmin == \A n \in liveAdmin : n \in kept /\ sayAdmin[n]

\* A set-aside name is not in the live list.
AsideNotLive == \A n \in aside : n \notin kept

\* A roster of only the harness name keeps that name.
OnlyHarnessStays == (present = {"claude"}) => ("claude" \in kept /\ aside = {})

=============================================================================
