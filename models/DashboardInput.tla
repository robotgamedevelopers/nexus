--------------------------- MODULE DashboardInput ---------------------------
\* UIKit shows the Prax view as first responder. laidOut can resign, then
\* setEditing takes the responder back whenever editing changes. On touch
\* a page may hold it for that transition alone, with another frame due.
\* With hardware the responder carries key presses without a keyboard bar.
CONSTANT Fault
VARIABLES editing, responder, again, page, hardware
vars == <<editing, responder, again, page, hardware>>
Init == editing = FALSE /\ responder = TRUE /\ again = FALSE /\ page = FALSE /\ hardware = FALSE

Frame(text, dashboard, keys) ==
    LET hold == keys /\ Fault # "drop"
        after == IF text \/ ~dashboard THEN responder
                 ELSE IF hold THEN TRUE ELSE responder /\ Fault = "keep"
    IN /\ editing' = text
       /\ page' = dashboard
       /\ hardware' = keys
       /\ responder' = ((editing # text) \/ after)
       /\ again' = (dashboard /\ ~keys /\ ~text /\ editing /\ Fault # "skip")

Next == \E text, dashboard, keys \in BOOLEAN : Frame(text, dashboard, keys)
Spec == Init /\ [][Next]_vars
PageReleased == page /\ ~hardware /\ ~editing /\ ~again => ~responder
HardwareKeys == page /\ hardware => responder /\ ~again
FieldReady == editing => responder /\ ~again
Settles == again => page /\ ~hardware /\ ~editing
=============================================================================
