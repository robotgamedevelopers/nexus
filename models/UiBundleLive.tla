---------------------------- MODULE UiBundleLive ----------------------------
\* A single window, disconnected so only local applies change its file.
\* The wire instances continue to explore delivery independently. Here the
\* first three generations follow stock (0), with any intervening reads.
EXTENDS UiBundle
VARIABLE app
liveVars == <<vars, app>>

LiveValid == [w \in Windows |-> Bundles]

LiveInit ==
    /\ Init
    /\ srv = 0 /\ ~sends /\ ~takes[1] /\ local[1] = 0
    /\ app = LiveStart

Step(event, kind) ==
    IF event = "load"
    THEN /\ local[1] + 1 \in Bundles
         /\ kind \in LiveKinds
         /\ LiveLoad(1, kind, app, app')
    ELSE /\ event \in {"frame", "timer"}
         /\ kind = app.kind
         /\ LiveRead(1, event = "frame", app, app')

LiveNext ==
    \/ \E kind \in LiveKinds : Step("load", kind)
    \/ Step("frame", app.kind)
    \/ Step("timer", app.kind)

LiveSpec == LiveInit /\ [][LiveNext]_liveVars

NeverAdoptInvalidLocal ==
    IF app.kind = "good" THEN app.live = local[1]
    ELSE app.live = app.previous /\ app.live < local[1]

OneVerdictPerGeneration == app.writes = (IF local[1] = 0 THEN 0 ELSE 1)

VerdictMatches ==
    app.verdict = "none" \/ app.verdict = (IF app.live = local[1] THEN "yes" ELSE "no")
=============================================================================
