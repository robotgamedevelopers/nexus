-------------------- MODULE ClientTemplateMerge --------------------
EXTENDS Naturals

\* Zero is a tombstone in this finite abstraction. On the first connect
\* the window has no inheritance to remove. A first offer can add a
\* leaf, but never clears a local preference on account of an old removal.
Merge(local, seen, values, revisions) ==
    [i \in DOMAIN local |->
        IF revisions[i] > seen /\ (seen > 0 \/ values[i] # 0)
        THEN values[i] ELSE local[i]]
====================================================================
