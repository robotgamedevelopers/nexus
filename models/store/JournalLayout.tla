--------------------------- MODULE JournalLayout ---------------------------
(***************************************************************************)
(* A refinement of Journal.tla's RecUnits and Recover at the batch end.   *)
(* journal_walk --layout writes two records with 3 and 5 payload bytes,  *)
(* observes their on-disk lengths and opens every prefix of the second,   *)
(* then the complete write with each possible one-byte error. Both legacy *)
(* and new writers are covered. Checksums are exact as in Journal.tla.    *)
(***************************************************************************)
EXTENDS Integers, Sequences, JournalTraceData
CONSTANT Bug
VARIABLE i

Header == 16
Footer == 20
Body == 5
r == Trace[i]
Extra == IF r.framed THEN Footer ELSE 0
Physical == Header + Body + Extra
Declared == Header + Body + (IF Bug = "outside" THEN 0 ELSE Extra)

Whole == r.kept = Physical /\ r.bad = 0
\* With damage before the footer, the independent footer is whole. With damage in
\* the footer, the intact header fixes its position, length and expected sequence.
Direct == r.bad \in 1..(Header + Body)
ByHeader == r.bad \in (Header + Body + 1)..Physical
Evidence == r.framed /\ r.kept = Physical /\ (Direct \/ ByHeader) /\ Bug # "missing"
Saved == IF Evidence THEN r.kept ELSE 0

Init == i = 1
Next == i' = IF i = Len(Trace) THEN i ELSE i + 1
Spec == Init /\ [][Next]_i

ReaderFloor == /\ r.prior = Header + 3
               /\ r.size = Physical
               /\ Declared = Physical
DamageKept == r.framed /\ r.kept = Physical /\ r.bad # 0 => Saved = Physical
\* A complete but damaged legacy record has exactly the same recovery
\* decision as a strict prefix. The reversed claim that all such damage
\* leaves evidence must fail on the first damaged legacy write.
LegacyDistinguishable == ~r.framed /\ r.bad # 0 => r.damaged \/ r.saved # 0
TraceMatches == /\ r.replay = (IF Whole THEN 2 ELSE 1)
                /\ r.cut = (IF Whole THEN 0 ELSE r.kept)
                /\ r.damaged = Evidence
                /\ r.saved = Saved
=============================================================================
