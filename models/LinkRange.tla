----------------------------- MODULE LinkRange -----------------------------
EXTENDS Naturals

\* Link's Applier and its writer refinement share the same range rule.
AcceptRange(through, first, last) == first <= through + 1 /\ last > through
=============================================================================
