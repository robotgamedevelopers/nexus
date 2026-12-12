-------------------------- MODULE MCQuietReload --------------------------
EXTENDS MCSupervisor

\* Exercise the same retirement decision as Advance at an idle boundary. A local directory
\* change always requests a replacement. The first item is mail, the second a person's prompt.
VARIABLE r
ReloadInit ==
    /\ Init
    /\ r \in [here : BOOLEAN, login : BOOLEAN, busy : BOOLEAN, agents : BOOLEAN,
              absent : BOOLEAN, tighter : BOOLEAN, cont : BOOLEAN,
              mail : {"none", "held", "ready", "mixed"}]
ReloadSpec == ReloadInit /\ [][UNCHANGED <<vars, r>>]_<<vars, r>>

\* The reversed witnesses drop one observation at a time.
ObserveHere(v) == v
ObserveLogin(v) == v
ObserveBusy(v) == v
ObserveHeld(v) == v
ObserveWaiting(v) == v
AlwaysHere(v) == TRUE
NeverReported(v) == FALSE
NoHeld(v) == {}
NoWaiting(v) == <<>>

RetiresWhenDue ==
    LET mail == CASE r.mail = "none" -> <<>>
                  [] r.mail = "mixed" -> <<1, 2>>
                  [] OTHER -> <<1>>
        held == IF r.mail \in {"held", "mixed"} THEN {1} ELSE {}
        x == [s EXCEPT !.phase = "idle", !.dir = "next", !.agents = r.agents,
                       !.here = ObserveHere(r.here), !.busy = ObserveBusy(r.busy),
                       !.waiting = ObserveWaiting(mail), !.cont = IF r.cont THEN 3 ELSE 0,
                       !.absent = r.absent, !.lim = r.tighter]
        y == RetireChecked(Cleared, OtherLimit, x, ObserveLogin(r.login), ObserveHeld(held))
        due == ~r.here \/ r.login \/ r.absent \/ r.tighter \/ (~r.busy /\ ~r.agents)
               \/ r.cont \/ r.mail \in {"ready", "mixed"}
    IN IF due THEN y.retiring /\ y.phase = "ending" ELSE y = x
==========================================================================
