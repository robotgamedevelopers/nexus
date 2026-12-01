----------------------------- MODULE StaleRetire -----------------------------
(***************************************************************************)
(* One rule, shared by the two specs it crosses (docs/builds.md, "An       *)
(* adopted driver retires at idle" and "Install"):                         *)
(*                                                                         *)
(*   Retires      when the server swapped to retires a driver it adopted   *)
(*                from the build before: Supervisor.tla StaleQuiet         *)
(*                (RetireStale) and Install.tla RetireAtIdle both take it  *)
(*   WentThrough  what an install's confirm takes as a driver that went    *)
(*                through the swap: Install.tla DriversThrough             *)
(*                                                                         *)
(* So a driver the server retires on purpose is never a swap that failed   *)
(* (the studio, 2026-12-01: the confirm took four retired drivers as lost  *)
(* and rolled the install back; witness WInstallRetiredLost), and a driver *)
(* gone for any other reason is never taken as gone through it (witness    *)
(* WInstallLostAccepted).                                                  *)
(***************************************************************************)

\* A driver adopted from the build before (stale) is retired only at an idle point (quiet: no turn open, nothing
\* waiting, no continuation owed, no child agent, its harness not busy, not down), only when its harness reports every
\* kind of live work it runs between turns (reports), and never while its AI holds it (hold: retire_at_idle false).
Retires(stale, quiet, reports, hold) == stale /\ quiet /\ reports /\ ~hold

\* A driver up before a swap went through it when it is the same process still (same), or the server swapped to names
\* that very process as one it retired at idle (named: a `retired` line of its `processes` answer). Nothing else.
WentThrough(same, named) == same \/ named

=============================================================================
