---------------------------- MODULE BusRelease ----------------------------
(***************************************************************************)
(* The end of a server's bus hooks (src/server/bus_listener.h release and  *)
(* endBusThenServices, as nexus-server's stop and its swap call them).     *)
(*                                                                         *)
(* Each inbox this machine serves has one nova-bus hook, a process of the  *)
(* server's, holding the inbox's presence key in Redis. The next server's  *)
(* hook claims the inbox only once the key is gone: a hook asked to        *)
(* release (SIGTERM) deletes it and exits; a hook killed, or one whose     *)
(* Redis has gone when it releases, leaves it for its TTL (30 s), which    *)
(* the next hook waits out ("another hook holds this inbox"). The bus's    *)
(* Redis may be one of the server's own services (the studio's is), which  *)
(* a stop ends and a swap carries into the new image.                      *)
(*                                                                         *)
(* The server's end, in its order:                                         *)
(*   Term(h)        hook h asked to release (BusListeners::release)        *)
(*   Release(h)     h's release: the key deleted if Redis runs, else lost  *)
(*   Exit(h)        h exits, waited for by the server                      *)
(*   Hang(h)        h never answers its SIGTERM                            *)
(*   Kill(h)        a hung h killed past the release wait (reported); its  *)
(*                  key stays: the one case left to nova-bus's own         *)
(*                  owner check                                            *)
(*   StopServices   the services end, Redis among them (stop only)         *)
(*   ExitServer     the process ends (stop), or the swap's exec (swap)     *)
(*                                                                         *)
(* Kind is the server's end: "stop" (nexus-server stop, a handover's stop) *)
(* or "swap" (the services go on into the new image).                      *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Hooks

\* hungEver: the hooks that never answered their release, whose keys may stay to their TTL.
VARIABLES kind, phase, hook, key, redis, hungEver

vars == <<kind, phase, hook, key, redis, hungEver>>

\* up: serving; term: asked to release; released: deleted its key; lost: its release found no Redis; hung: will not
\* answer; gone: exited or killed.
HookStates == {"up", "term", "released", "lost", "hung", "gone"}

TypeOK ==
    /\ kind \in {"stop", "swap"}
    /\ phase \in {"serving", "releasing", "stopped", "exited"}
    /\ hook \in [Hooks -> HookStates]
    /\ key \in [Hooks -> {"held", "free", "stale"}]
    /\ redis \in BOOLEAN
    /\ hungEver \subseteq Hooks

Init ==
    /\ kind \in {"stop", "swap"}
    /\ phase = "serving"
    /\ hook = [h \in Hooks |-> "up"]
    /\ key = [h \in Hooks |-> "held"]
    /\ redis = TRUE
    /\ hungEver = {}

Term(h) ==
    /\ phase \in {"serving", "releasing"}
    /\ hook[h] = "up"
    /\ phase' = "releasing"
    /\ hook' = [hook EXCEPT ![h] = "term"]
    /\ UNCHANGED <<kind, key, redis, hungEver>>

Release(h) ==
    /\ hook[h] = "term"
    /\ hook' = [hook EXCEPT ![h] = IF redis THEN "released" ELSE "lost"]
    /\ key' = [key EXCEPT ![h] = IF redis THEN "free" ELSE "stale"]
    /\ UNCHANGED <<kind, phase, redis, hungEver>>

Exit(h) ==
    /\ hook[h] \in {"released", "lost"}
    /\ hook' = [hook EXCEPT ![h] = "gone"]
    /\ UNCHANGED <<kind, phase, key, redis, hungEver>>

Hang(h) ==
    /\ hook[h] = "term"
    /\ hook' = [hook EXCEPT ![h] = "hung"]
    /\ hungEver' = hungEver \cup {h}
    /\ UNCHANGED <<kind, phase, key, redis>>

\* Only a hook that will not answer is killed: one releasing is waited for.
Kill(h) ==
    /\ phase = "releasing"
    /\ hook[h] = "hung"
    /\ hook' = [hook EXCEPT ![h] = "gone"]
    /\ key' = [key EXCEPT ![h] = "stale"]
    /\ UNCHANGED <<kind, phase, redis, hungEver>>

AllGone == \A h \in Hooks : hook[h] = "gone"

\* The services end only once every hook has gone (endBusThenServices).
StopServices ==
    /\ kind = "stop"
    /\ phase = "releasing"
    /\ AllGone
    /\ phase' = "stopped"
    /\ redis' = FALSE
    /\ UNCHANGED <<kind, hook, key, hungEver>>

ExitServer ==
    /\ \/ kind = "stop" /\ phase = "stopped"
       \/ kind = "swap" /\ phase = "releasing" /\ AllGone
    /\ phase' = "exited"
    /\ UNCHANGED <<kind, hook, key, redis, hungEver>>

Next ==
    \/ \E h \in Hooks : Term(h) \/ Release(h) \/ Exit(h) \/ Hang(h) \/ Kill(h)
    \/ StopServices
    \/ ExitServer

Spec == Init /\ [][Next]_vars

\* When the server has ended, no inbox's key is left behind by a hook that answered its release: the next server's
\* hook claims each at once. Only a hook that never answered (killed, and reported) may leave its key to its TTL.
NextClaimsAtOnce == phase = "exited" => \A h \in Hooks : key[h] = "free" \/ h \in hungEver

\* Every hook has ended when the server has.
NoHookOutlives == phase = "exited" => AllGone
=============================================================================
