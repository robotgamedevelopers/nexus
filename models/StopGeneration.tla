------------------------- MODULE StopGeneration -------------------------
\* Two windows with one AI. The pending action can wait behind a choice,
\* an upload or a reconnect. The other window can stop twice before it lands.
EXTENDS Naturals
CONSTANT Bug
VARIABLES generation, observed, held, saved, stopped, stale, freshRefused
vars == <<generation, observed, held, saved, stopped, stale, freshRefused>>
Init == /\ generation = 1 /\ observed = 1 /\ saved = 1
        /\ held = 0 /\ stopped = FALSE /\ stale = FALSE /\ freshRefused = FALSE
Compose == /\ held = 0 /\ held' = observed
           /\ UNCHANGED <<generation, observed, saved, stopped, stale, freshRefused>>
Observe == /\ observed' = generation
           /\ UNCHANGED <<generation, held, saved, stopped, stale, freshRefused>>
Stop == /\ generation < 3
        /\ generation' = generation + 1
        /\ saved' = IF Bug = "volatile" THEN saved ELSE generation'
        /\ stopped' = TRUE
        /\ UNCHANGED <<observed, held, stale, freshRefused>>
Restart == /\ generation' = saved
           /\ UNCHANGED <<observed, held, saved, stopped, stale, freshRefused>>
\* A fresh prompt from the stopping window releases the hold but must
\* not make an older action current again.
NewPrompt == /\ stopped' = FALSE
             /\ UNCHANGED <<generation, observed, held, saved, stale, freshRefused>>
Finish == LET stamp == IF Bug = "restamp" THEN observed ELSE held
              accept == Bug = "unchecked" \/ stamp = generation
                        \/ (Bug = "onlyWhileStopped" /\ ~stopped)
          IN /\ held # 0 /\ held' = 0
             /\ stale' = (accept /\ held # generation)
             /\ freshRefused' = (~accept /\ held = generation)
             /\ stopped' = (stopped /\ ~accept)
             /\ UNCHANGED <<generation, observed, saved>>
Next == Compose \/ Observe \/ Stop \/ Restart \/ NewPrompt \/ Finish
Spec == Init /\ [][Next]_vars
NoLateSend == ~stale
CurrentAccepted == ~freshRefused
BarrierDurable == saved = generation
=========================================================================
