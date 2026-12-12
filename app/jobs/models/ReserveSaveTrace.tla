--------------------------- MODULE ReserveSaveTrace ---------------------------
EXTENDS Naturals, Sequences, ReserveSaveData

\* Trace rows are independent trials. A snapshot records capacity, free slots
\* and seconds remaining on the owner's lease (zero for no lease).
Empty == <<1, 1, 0>>
Held == <<1, 0, 900>>
Actions == <<"set", "acquire", "renew", "release">>
Before == <<Empty, Empty, Held, Held>>
After == << <<2, 2, 0>>, Held, <<1, 0, 1800>>, Empty >>

VARIABLE trial
Init == trial = 1
Next == /\ trial < Len(Actions)
        /\ trial' = trial + 1
Spec == Init /\ [][Next]_trial
SaveIsAtomic ==
    LET row == Observed[trial] IN
    /\ Len(Observed) = Len(Actions)
    /\ row.action = Actions[trial]
    /\ row.prior = Before[trial]
    /\ row.live = Before[trial]
    /\ row.durable = Before[trial]
    /\ row.retried = After[trial]
    /\ row.saved = After[trial]
=============================================================================
