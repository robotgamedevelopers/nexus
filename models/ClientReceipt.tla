------------------------- MODULE ClientReceipt -------------------------
(* One client, one incoming revision newer than the saved receipt. A crash
   may preserve a visible rename before its directory sync. The next call
   must confirm that name before claiming the revision has been saved. *)
CONSTANT Fault
VARIABLES stage, fileSafe, nameSafe, confirmed
vars == <<stage, fileSafe, nameSafe, confirmed>>

Init ==
    /\ stage = "tmp"
    /\ fileSafe = FALSE
    /\ nameSafe = FALSE
    /\ confirmed = FALSE

Write ==
    /\ stage = "tmp"
    /\ stage' = "rename"
    /\ fileSafe' = (Fault # "skipFile")
    /\ UNCHANGED <<nameSafe, confirmed>>

Rename ==
    /\ stage = "rename"
    /\ stage' = "visible"
    /\ UNCHANGED <<fileSafe, nameSafe, confirmed>>

Flush ==
    /\ stage \in {"visible", "retry"}
    /\ stage' = "saved"
    /\ nameSafe' = (Fault # "skipDir")
    /\ confirmed' = TRUE
    /\ UNCHANGED fileSafe

Retry ==
    /\ stage = "visible"
    /\ stage' = "retry"
    /\ confirmed' = (Fault = "trustVisible")
    /\ UNCHANGED <<fileSafe, nameSafe>>

Crash ==
    /\ ~confirmed
    /\ stage' \in (IF stage \in {"visible", "retry"} THEN {"tmp", "retry"} ELSE {"tmp"})
    /\ fileSafe' = (stage' = "retry" /\ fileSafe)
    /\ UNCHANGED <<nameSafe, confirmed>>

Next == Write \/ Rename \/ Flush \/ Retry \/ Crash \/ (confirmed /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars
ReceiptDurable == confirmed => (fileSafe /\ nameSafe)
========================================================================
