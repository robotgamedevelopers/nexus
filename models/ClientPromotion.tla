------------------------ MODULE ClientPromotion ------------------------
(* The relay checks link and request identity before passing a response  *)
(* to ClientPromotion. This checks the decisions within that exchange.  *)
(* Source and acknowledgment can be lost (0), refused (1) or taken (2). *)
(* Disk success is independent of the source's final acknowledgment.    *)
EXTENDS Naturals, Sequences, ClientPromotionData
VARIABLE i

Init == i = 1
Next == i' = IF i = Len(Trace) THEN i ELSE i + 1
Spec == Init /\ [][Next]_i

Coverage ==
    /\ Len(Trace) = 18
    /\ \A j \in 1..18 : LET r == Trace[j] IN
        /\ r.source = (j-1) \div 6
        /\ r.disk = ((j-1) \div 3) % 2
        /\ r.ack = (j-1) % 3

PublishedBeforeReceipt ==
    LET r == Trace[i] IN r.remember = 1 => r.committed = 1

Matches ==
    LET r == Trace[i]
        valid == r.source = 2
        written == valid /\ r.disk = 1
        bit(b) == IF b THEN 1 ELSE 0
    IN /\ r.asked = 1
       /\ r.attempted = bit(valid)
       /\ r.committed = bit(written)
       /\ r.remember = bit(written)
       /\ r.reported = bit(written)
       /\ r.error = bit(~written)
       /\ r.uncertain = bit(written /\ r.ack # 2)
========================================================================
