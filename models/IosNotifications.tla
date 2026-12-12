------------------------- MODULE IosNotifications --------------------------
\* src/ios_notifications.h: notices waiting for a single asynchronous permission answer.
CONSTANT Fault
Sessions == {1, 2}
VARIABLES asked, checking, pending, check, delivered, permitted
vars == <<asked, checking, pending, check, delivered, permitted>>

Init == /\ asked = FALSE /\ checking = FALSE /\ pending = {}
        /\ check = "none" /\ delivered = {} /\ permitted = {}

Post(s) == /\ check' = IF checking THEN "pending" ELSE IF asked THEN "settings" ELSE "request"
           /\ asked' = TRUE /\ checking' = TRUE /\ pending' = pending \cup {s}
           /\ delivered' = IF Fault = "early" THEN {s} ELSE {}
           /\ permitted' = {}

Withdraw(s) == /\ UNCHANGED <<asked, checking>>
               /\ pending' = pending \ {s}
               /\ check' = "none" /\ delivered' = {} /\ permitted' = {}

Answer(grant) == /\ checking /\ checking' = FALSE /\ UNCHANGED asked
                 /\ pending' = {} /\ check' = "none"
                 /\ delivered' = IF grant \/ Fault = "denied" THEN pending ELSE {}
                 /\ permitted' = IF grant THEN pending ELSE {}

Next == \/ \E s \in Sessions : Post(s) \/ Withdraw(s)
        \/ \E grant \in BOOLEAN : Answer(grant)
Spec == Init /\ [][Next]_vars

OnlyAuthorized == delivered = permitted
OneCheck == (pending # {} => checking) /\ (checking => asked)
=============================================================================
