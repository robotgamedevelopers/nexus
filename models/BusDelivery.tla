----------------------------- MODULE BusDelivery -----------------------------
\* Three lanes receive the same stream ID. A message is (lane, id), never
\* (recipient, id): a lane is one stream on one Redis to one recipient
\* (sync::BusLane), and two streams may mint the same ID in the same
\* millisecond (two senders' lanes to one recipient). ada and bo are each
\* recipient's own inbox stream; ada2 is a second stream to ada. The receipt key
\* includes the lane (busReceiptKey: recipient, and a token of Redis and stream).
\* Hub::receiveBus commits the receipt, bubble and prepared turn in one
\* journal record. admissions counts records even after their bubbles clear.
\* LoopPass models a crash anywhere in a batch. For one admission the record
\* either survives (Flush, then Restart) or does not (Restart before Flush).
EXTENDS Naturals, Sequences

Inboxes == {"ada", "bo", "ada2"}
Recipient(i) == IF i = "ada2" THEN "ada" ELSE i
Empty == [receipts |-> {}, visible |-> [i \in Inboxes |-> 0],
          admissions |-> [i \in Inboxes |-> 0]]

VARIABLES mem, disk, pending, ready, acknowledged
vars == <<mem, disk, pending, ready, acknowledged>>
Init == /\ mem = Empty /\ disk = Empty /\ pending = {} /\ ready = {} /\ acknowledged = {}

Receive(i, seen) ==
    /\ i \notin pending \cup ready
    /\ mem' = IF seen THEN mem ELSE
          [mem EXCEPT !.receipts = @ \cup {i}, !.admissions[i] = @ + 1, !.visible[i] = @ + 1]
    /\ pending' = pending \cup {i}
    /\ UNCHANGED <<disk, ready, acknowledged>>

Clear(i) == /\ mem' = [mem EXCEPT !.visible[i] = 0]
            /\ UNCHANGED <<disk, pending, ready, acknowledged>>

Flush == /\ disk' = mem /\ ready' = ready \cup pending /\ pending' = {}
         /\ UNCHANGED <<mem, acknowledged>>

Reply(i, allowed) ==
    /\ i \in allowed
    /\ acknowledged' = acknowledged \cup {i}
    /\ ready' = ready \ {i} /\ pending' = pending \ {i}
    /\ UNCHANGED <<mem, disk>>

Restart == /\ mem' = disk /\ pending' = {} /\ ready' = {}
           /\ UNCHANGED <<disk, acknowledged>>

\* receipt: what a receipt is keyed by: "lane" (the code), "recipient" (the key
\* before 2026-12-12, which drops the second lane's message), "global" (none).
Seen(i, receipt) == CASE receipt = "global" -> mem.receipts # {}
                      [] receipt = "recipient" -> \E j \in mem.receipts : Recipient(j) = Recipient(i)
                      [] OTHER -> i \in mem.receipts

Advance(early, dedupFromBubble, receipt) ==
    \/ \E i \in Inboxes :
          \/ Receive(i, IF dedupFromBubble THEN mem.visible[i] > 0 ELSE Seen(i, receipt))
          \/ Reply(i, IF early THEN pending \cup ready ELSE ready)
          \/ Clear(i)
    \/ Flush \/ Restart

Spec == Init /\ [][Advance(FALSE, FALSE, "lane")]_vars
EarlyReply == Init /\ [][Advance(TRUE, FALSE, "lane")]_vars
DedupFromBubble == Init /\ [][Advance(FALSE, TRUE, "lane")]_vars
GlobalReceipt == Init /\ [][Advance(FALSE, FALSE, "global")]_vars
RecipientReceipt == Init /\ [][Advance(FALSE, FALSE, "recipient")]_vars

AckOnlyDurable == acknowledged \subseteq disk.receipts
AdmittedOnce == \A i \in Inboxes : mem.admissions[i] <= 1
ReceiptHasAdmission == \A i \in disk.receipts : disk.admissions[i] = 1
=============================================================================
