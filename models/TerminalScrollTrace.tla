---------------------- MODULE TerminalScrollTrace ----------------------
EXTENDS Integers, Sequences, TerminalScrollTraceData
VARIABLES live, history, anchors, index
T == INSTANCE TerminalScroll WITH Capacity <- Capacity, Limit <- Limit, Fault <- FALSE
Init == T!Init /\ index = 1
Next == /\ index < Len(Walk)
        /\ index' = index + 1
        /\ LET step == Walk[index']
           IN IF step.reader = 0 THEN T!Output ELSE T!Read(step.reader, step.anchor)
TraceMatches == /\ Walk[index].oldest = T!Oldest(live)
                /\ \A i \in 1..2 : Walk[index].pages[i] = T!Rows(live, anchors[i])
=========================================================================
