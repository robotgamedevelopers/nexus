---------------------------- MODULE WindowScratch ----------------------------
(***************************************************************************)
(* The window host's one scratch buffer (core/window/shared_scratch.h,      *)
(* SharedScratch; its user: LinuxHost::upload_surface in                   *)
(* core/window/linux.cpp, which reads a child's external shm surface into   *)
(* it and copies it into the ring slot's own buffer).                      *)
(*                                                                         *)
(* The state it owns: who holds the buffer (0 for free), what each slot is  *)
(* doing with it (idle, checked: the racy witness's half-taken step, using) *)
(* and the bytes each buffer keeps (it keeps the largest size it was given; *)
(* there is one buffer, Shared, unless Mode is "perslot"). A slot asks for *)
(* n bytes: past Limit it is refused (too_long), while another slot holds   *)
(* the buffer it is refused (busy), otherwise it holds the buffer, which    *)
(* grows to n when n is larger. Release frees it. A failed allocation       *)
(* frees it again at once, which is a stutter here.                         *)
(*                                                                         *)
(* Mode "shared" is the code (a compare-and-swap of holder from 0). The     *)
(* reversed witnesses (witnesses/):                                         *)
(*   "racy"    the take is a check and then a separate set: two slots both  *)
(*             see the buffer free and both use it at once (Exclusive       *)
(*             fails)                                                       *)
(*   "perslot" the code before this change: a scratch buffer of its own    *)
(*             in every slot; two slots each keep a frame at the bound, so  *)
(*             core keeps more scratch than the display takes (Bounded      *)
(*             fails)                                                       *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Slots, Limit, Mode

ASSUME Mode \in {"shared", "racy", "perslot"}
ASSUME Slots \subseteq Nat \ {0} /\ Slots # {}
ASSUME Limit \in Nat \ {0}

VARIABLES
    holder,  \* the slot that holds the shared buffer, 0 for free
    pc,      \* pc[s]: "idle", "checked" (racy only) or "using"
    want,    \* want[s]: the bytes slot s asked for (racy only: carried from the check to the set)
    cap      \* cap[b]: the bytes buffer b keeps

vars == <<holder, pc, want, cap>>

Sizes == 1..(Limit + 1)
Shared == CHOOSE x \in Slots : \A y \in Slots : x <= y
BufOf(s) == IF Mode = "perslot" THEN s ELSE Shared
Max(a, b) == IF a >= b THEN a ELSE b

RECURSIVE SumOver(_, _)
SumOver(f, S) == IF S = {} THEN 0 ELSE LET x == CHOOSE y \in S : TRUE IN f[x] + SumOver(f, S \ {x})

Init ==
    /\ holder = 0
    /\ pc = [s \in Slots |-> "idle"]
    /\ want = [s \in Slots |-> 0]
    /\ cap = [b \in Slots |-> 0]

\* Asked past the bound: refused, nothing changes.
TooLong(s, n) ==
    /\ pc[s] = "idle" /\ n > Limit
    /\ UNCHANGED vars

\* The code's take: compare-and-swap holder from free to s, then grow the buffer.
Acquire(s, n) ==
    /\ Mode = "shared"
    /\ pc[s] = "idle" /\ n <= Limit /\ holder = 0
    /\ holder' = s
    /\ pc' = [pc EXCEPT ![s] = "using"]
    /\ cap' = [cap EXCEPT ![Shared] = Max(@, n)]
    /\ UNCHANGED want

\* The code's refusal while another slot holds it.
Busy(s, n) ==
    /\ Mode # "perslot"
    /\ pc[s] = "idle" /\ n <= Limit /\ holder # 0
    /\ UNCHANGED vars

\* Witness "racy": the take split in two.
Check(s, n) ==
    /\ Mode = "racy"
    /\ pc[s] = "idle" /\ n <= Limit /\ holder = 0
    /\ pc' = [pc EXCEPT ![s] = "checked"]
    /\ want' = [want EXCEPT ![s] = n]
    /\ UNCHANGED <<holder, cap>>
Set(s) ==
    /\ Mode = "racy"
    /\ pc[s] = "checked"
    /\ holder' = s
    /\ pc' = [pc EXCEPT ![s] = "using"]
    /\ cap' = [cap EXCEPT ![Shared] = Max(@, want[s])]
    /\ want' = [want EXCEPT ![s] = 0]

\* Witness "perslot": each slot reads into its own buffer, which keeps its largest size.
UseOwn(s, n) ==
    /\ Mode = "perslot"
    /\ pc[s] = "idle" /\ n <= Limit
    /\ pc' = [pc EXCEPT ![s] = "using"]
    /\ cap' = [cap EXCEPT ![s] = Max(@, n)]
    /\ UNCHANGED <<holder, want>>

\* The lease ends: the buffer is free again (its bytes are kept).
Release(s) ==
    /\ pc[s] = "using"
    /\ pc' = [pc EXCEPT ![s] = "idle"]
    /\ holder' = IF Mode = "perslot" THEN holder ELSE 0
    /\ UNCHANGED <<want, cap>>

Next == \E s \in Slots :
    \/ Release(s) \/ Set(s)
    \/ \E n \in Sizes : TooLong(s, n) \/ Acquire(s, n) \/ Busy(s, n) \/ Check(s, n) \/ UseOwn(s, n)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ holder \in Slots \cup {0}
    /\ pc \in [Slots -> {"idle", "checked", "using"}]
    /\ want \in [Slots -> 0..(Limit + 1)]
    /\ cap \in [Slots -> 0..(Limit + 1)]

\* No two slots read into one buffer at once.
Exclusive == \A s, t \in Slots : (s # t /\ pc[s] = "using" /\ pc[t] = "using") => BufOf(s) # BufOf(t)

\* In the code, the slot using the buffer is the one holder names, and a free buffer has no user.
HolderIsUser == Mode = "shared" => \A s \in Slots : (pc[s] = "using") <=> (holder = s)

\* Core keeps at most one bound's worth of scratch, however many slots there are.
Bounded == SumOver(cap, Slots) <= Limit
=============================================================================
