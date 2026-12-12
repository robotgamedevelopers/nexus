--------------------------- MODULE DashboardInput ---------------------------
\* UIKit shows the Prax view as first responder. laidOut can resign, then
\* setEditing takes the responder back whenever editing changes. The bare
\* Dashboard may hold it for that transition alone, with another frame due.
CONSTANT Fault
VARIABLES editing, responder, again, page
vars == <<editing, responder, again, page>>
Init == editing = FALSE /\ responder = TRUE /\ again = FALSE /\ page = FALSE

Frame(text, dashboard) ==
    LET change == editing # text
        resign == IF text THEN ~editing ELSE dashboard /\ ~editing /\ Fault # "keep"
    IN /\ editing' = text
       /\ page' = dashboard
       /\ responder' = (change \/ (responder /\ ~resign))
       /\ again' = (dashboard /\ ~text /\ editing /\ Fault # "skip")

Next == \E text, dashboard \in BOOLEAN : Frame(text, dashboard)
Spec == Init /\ [][Next]_vars
PageReleased == page /\ ~editing /\ ~again => ~responder
FieldReady == editing => responder /\ ~again
Settles == again => page /\ ~editing
=============================================================================
