---------------------------- MODULE Disconnected ----------------------------
(***************************************************************************)
(* The window's "Disconnected" popup: app/window/disconnected.h              *)
(* (DisconnectNotice, and disconnect_covers for the tabs it covers), as     *)
(* app/engine/engine.cpp drives it once a frame and the game draws it.     *)
(*                                                                         *)
(* The link (Reconnect.tla) decides when the server is lost: ended by its  *)
(* server, or not heard for kQuietMs. This module is what the window shows *)
(* of that: once the link has been lost for the grace (so that a handover *)
(* that reconnects at once shows nothing), every dashboard and AI tab      *)
(* shows one still "Disconnected" card, and terminal tabs keep working     *)
(* with none; it stays up for as long as the link is lost, and goes the    *)
(* frame the link is heard again.                                          *)
(*                                                                         *)
(* The environment moves the link (Down, Up: the server lost and heard     *)
(* again, as the link's snapshot says) and the selected tab (Select);      *)
(* time passes (Wait: the grace ends). The window's frame (Pass) reads the *)
(* link and steps the notice.                                              *)
(*                                                                         *)
(* Outside this model: a server of another wire. Its refusal shows the     *)
(* same card at once, on the same tabs, with no grace, for as long as the  *)
(* link is refused (WindowShell::disconnected_holds); it has no state of   *)
(* its own. Properties here are of the notice alone.                       *)
(*                                                                         *)
(* State:                                                                  *)
(*   net     the link as the link thread last published it: up or down    *)
(*   seen    the link as the latest pass read it                          *)
(*   notice  live, grace (lost, the grace not yet over) or shown           *)
(*   waited  with grace: the grace is over (DisconnectNotice::grace_over)   *)
(*   tab     the kind of the tab selected                                  *)
(*   popup   the selected tab shows the card                               *)
(*                                                                         *)
(* Properties:                                                             *)
(*   PopupIffShown      the card shows iff the notice is shown and the tab *)
(*                      is a dashboard's or an AI's                        *)
(*   TerminalsFree      a terminal tab never shows it                      *)
(*   ShownOnlyDown      the notice is shown only while the link it read    *)
(*                      is down, and live only while it is up              *)
(*   NoBlink            while the link stays down, a card shown stays      *)
(*   NoFlash            the card comes up only from a grace that is over   *)
(*   Shows              a link that stays down comes to show the card      *)
(*   ReconnectClears    a link heard again clears the card                *)
(***************************************************************************)
EXTENDS Naturals

Kinds == {"dashboard", "ai", "terminal"}
\* disconnect_covers: the tabs that show the card. Terminals run on this machine and never need the server.
Covered == {"dashboard", "ai"}

VARIABLES net, seen, notice, waited, tab, popup

vars == <<net, seen, notice, waited, tab, popup>>

TypeOK ==
    /\ net \in {"up", "down"}
    /\ seen \in {"up", "down"}
    /\ notice \in {"live", "grace", "shown"}
    /\ waited \in BOOLEAN
    /\ tab \in Kinds
    /\ popup \in BOOLEAN
    /\ waited => notice = "grace"

ShowsOn(n, t) == n = "shown" /\ t \in Covered

Init ==
    /\ net = "up"
    /\ seen = "up"
    /\ notice = "live"
    /\ waited = FALSE
    /\ tab \in Kinds
    /\ popup = FALSE

\* The link thread publishes that the server is lost, or heard again.
Down ==
    /\ net = "up"
    /\ net' = "down"
    /\ UNCHANGED <<seen, notice, waited, tab, popup>>
Up ==
    /\ net = "down"
    /\ net' = "up"
    /\ UNCHANGED <<seen, notice, waited, tab, popup>>

\* The person selects another tab.
Select(k) ==
    /\ tab' = k
    /\ popup' = ShowsOn(notice, k)
    /\ UNCHANGED <<net, seen, notice, waited>>

\* Time passes until the grace is over.
Wait ==
    /\ notice = "grace"
    /\ ~waited
    /\ waited' = TRUE
    /\ UNCHANGED <<net, seen, notice, tab, popup>>

\* DisconnectNotice::observe, once a frame, and the view's card from it.
NextNotice(n, l, w) ==
    IF l = "up" THEN "live"
    ELSE IF n = "live" THEN "grace"
    ELSE IF n = "grace" /\ w THEN "shown"
    ELSE n

PassWith(Step(_, _, _)) ==
    /\ seen' = net
    /\ notice' = Step(notice, net, waited)
    /\ waited' = (notice' = "grace" /\ notice = "grace" /\ waited)
    /\ popup' = ShowsOn(notice', tab)
    /\ <<seen', notice', waited', popup'>> # <<seen, notice, waited, popup>>
    /\ UNCHANGED <<net, tab>>
Pass == PassWith(NextNotice)

Next ==
    \/ Down
    \/ Up
    \/ \E k \in Kinds : Select(k)
    \/ Wait
    \/ Pass

\* The link comes and goes as it will; the window's frames and time are sure to happen.
Fairness == WF_vars(Pass) /\ WF_vars(Wait)

Spec == Init /\ [][Next]_vars /\ Fairness

PopupIffShown == popup <=> ShowsOn(notice, tab)
TerminalsFree == tab = "terminal" => ~popup
ShownOnlyDown == /\ notice = "shown" => seen = "down"
                 /\ notice = "live" <=> seen = "up"

NoBlink == [][notice = "shown" /\ net' = "down" /\ net = "down" => notice' = "shown"]_vars
NoFlash == [][notice' = "shown" /\ notice # "shown" => notice = "grace" /\ waited]_vars

Shows == (net = "down") ~> (net = "up" \/ notice = "shown")
ReconnectClears == (net = "up") ~> (net = "down" \/ (notice = "live" /\ ~popup))

=============================================================================
