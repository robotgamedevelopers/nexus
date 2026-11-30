--------------------------- MODULE BusPeerFilter ---------------------------
\* One inbox, one candidate sender, two delivery IDs. A completed registry read
\* supplies evidence for a delivery only if it started after that delivery
\* was observed. BusDelivery models the flush of the resulting receipt.
\* A filtered ("other") delivery's receipt is its retained envelope (server/bus_attachment.h), never a store
\* record; an AI's is its store record. tests/model/bus_peer_trace.cpp reads both where they are.
\*
\* The properties are stated on the evidence and the receipts, never on the rule Decide applies: a decision of the
\* code that the evidence does not support fails them whichever way it was reached (the trace takes the code's own
\* decision, Decided). Fault plants a wrong decision for the reversed witnesses; "none" for the spec.
EXTENDS Naturals

CONSTANT Fault
Ids == {1, 2}
\* A genuinely empty registry withdraws the inbox grant as well as every sender.
\* "other" is a valid registry retaining the inbox but omitting the candidate sender.
Answers == {"unavailable", "empty", "other", "ai"}
\* decision: what the last step decided for the delivery offered, "none" after an offer or a read (a decision is
\* about the evidence it was made on). filtered: the retained envelopes; stored: the store's records.
VARIABLES id, fresh, history, receipts, filtered, stored, decision
vars == <<id, fresh, history, receipts, filtered, stored, decision>>
Init == /\ id = 0 /\ fresh = "unavailable" /\ history = "unavailable"
        /\ receipts = {} /\ filtered = {} /\ stored = {} /\ decision = "none"

Offer(i) == /\ id' = i /\ fresh' = "unavailable" /\ decision' = "none"
            /\ UNCHANGED <<history, receipts, filtered, stored>>

Read(answer, beganAfterOffer) ==
    /\ fresh' = IF beganAfterOffer THEN answer ELSE "unavailable"
    /\ history' = IF answer = "unavailable" THEN history ELSE answer
    /\ decision' = "none"
    /\ UNCHANGED <<id, receipts, filtered, stored>>

\* The delivery offered is decided `used`: an AI's is stored, a filtered one's envelope retained, each a receipt.
Decided(used) ==
    /\ id \in Ids
    /\ decision' = used
    /\ receipts' = IF used \in {"ai", "other"} THEN receipts \cup {id} ELSE receipts
    /\ filtered' = IF used = "other" THEN filtered \cup {id} ELSE filtered
    /\ stored' = IF used = "ai" THEN stored \cup {id} ELSE stored
    /\ UNCHANGED <<id, fresh, history>>

Classify(answer) == IF answer \in {"unavailable", "empty"} THEN "wait" ELSE answer
Decide(fault) ==
    /\ id \in Ids
    /\ LET correct == IF id \in receipts THEN "replay" ELSE Classify(fresh)
           used == CASE fault = "use-cache" /\ correct = "wait" /\ history = "ai" -> "ai"
                     [] fault = "filter-outage" /\ correct = "wait" -> "other"
                     [] fault = "stall-unknown" /\ correct = "other" -> "wait"
                     [] fault = "forget-filter" /\ id \in receipts \ stored /\ fresh = "ai" -> "ai"
                     [] OTHER -> correct
       IN Decided(used)

Next(fault) == \/ \E i \in Ids : Offer(i)
               \/ \E answer \in Answers, beganAfterOffer \in BOOLEAN : Read(answer, beganAfterOffer)
               \/ Decide(fault)
Spec == Init /\ [][Next(Fault)]_vars

\* A decision is the one its evidence supports: an AI's or a filtered delivery only on a read begun after the
\* delivery was offered that named the sender so; a wait only with no such read and no receipt; a replay only of a
\* delivery with its receipt.
DecisionMatchesEvidence ==
    /\ decision = "ai" => fresh = "ai"
    /\ decision = "other" => fresh = "other"
    /\ decision = "wait" => fresh \in {"unavailable", "empty"} /\ id \notin receipts
    /\ decision = "replay" => id \in receipts
\* A delivery filtered is never stored later: its retained envelope is its receipt, and it stays filtered.
FilteredNeverStored == filtered \cap stored = {}
AllStoredHaveReceipts == stored \subseteq receipts
=============================================================================
