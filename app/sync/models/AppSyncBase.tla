---------------------------- MODULE AppSyncBase ----------------------------
(* What both halves of AppSync (AppSyncStoreHalf, AppSyncCmdHalf) share: the reversed-witness switch
   and the arithmetic. No variables: a half sees only its own. *)
EXTENDS Integers, Sequences, FiniteSets

CONSTANT Bug  \* "none", or the one reversed witness active (AppSync.tla lists them)

Min(S) == CHOOSE m \in S : \A p \in S : m <= p
Max(S) == CHOOSE m \in S : \A p \in S : m >= p
Max2(a, b) == IF a >= b THEN a ELSE b
=============================================================================
