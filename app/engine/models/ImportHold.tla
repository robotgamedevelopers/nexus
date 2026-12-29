----------------------------- MODULE ImportHold -----------------------------
\* What an import from v1 holds back, until when, and the way back (app/engine/import_hold.h, app/migration/importer.cpp,
\* importer_gate.cpp, tools/nexus-switch).
\*
\* The disk is v2's state directory: how far the import came (dir), what v1 still owed and v2 may not see yet (owed), the hold
\* (hold), and the file that is the person's word (go). The server looks at the two at its open and at each tick, on one
\* thread. The import, the release and the server may each end at any step ("cut"); the release and the end of the hold are one
\* transaction each, and the word's file is removed after its transaction. The release and the way back are for a server that is
\* down: the store's lock refuses the one, the switch script the other.
\* Not modelled: what v1 does again after the way back, and what it costs once an AI has started (the script says both).
EXTENDS Naturals

CONSTANT Mode   \* "right", or a planted defect: "nohold", "eager", "early", "unmark", "twice", "live", "unseen", "unsaved"

VARIABLES
    dir,      \* "none" | "partial" | "whole"
    owed,     \* what v1 still owed is in the store, held back
    hold,     \* the hold is in the store
    go,       \* the word's file is there
    server,   \* v2's: "down" | "held" | "free"
    v1,       \* "stopped" | "running"
    word,     \* the person said go, of this import
    started,  \* an AI of this import started
    waiting,  \* the conversations' directories, taken whole, are not compared with v1's yet (homes_check.h)
    saved,    \* v1's harness homes are cloned into the backup, which is done once v2 is up
    given     \* how often what v1 owed was given to the AIs of this import

vars == <<dir, owed, hold, go, server, v1, word, started, given, waiting, saved>>

Init == /\ dir = "none" /\ owed = FALSE /\ hold = FALSE /\ go = FALSE /\ server = "down" /\ v1 = "stopped"
        /\ word = FALSE /\ started = FALSE /\ given = 0 /\ waiting = FALSE /\ saved = FALSE

Import(stop) ==
    /\ dir = "none" /\ v1 = "stopped"
    /\ IF stop = "cut" THEN dir' = "partial" /\ UNCHANGED <<owed, hold, waiting>>
                       ELSE dir' = "whole" /\ owed' = TRUE /\ hold' = (Mode # "nohold") /\ waiting' = TRUE
    /\ UNCHANGED <<go, server, v1, word, started, given, saved>>
\* A second import over one that is there, and an open of one that is not whole, are refused.
Refused(what) == /\ \/ what = "import" /\ dir # "none"
                    \/ what = "open" /\ dir = "partial"
                    \/ what = "release" /\ (dir = "partial" \/ server # "down")
                 /\ UNCHANGED vars
\* The script puts what a cut import left aside.
Clear == dir = "partial" /\ dir' = "none" /\ UNCHANGED <<owed, hold, go, server, v1, word, started, given, waiting, saved>>

Release(stop) ==
    /\ dir = "whole" /\ server = "down"
    /\ IF stop = "cut" \/ (~owed /\ Mode # "twice") THEN UNCHANGED <<owed, given>>
       ELSE owed' = FALSE /\ given' = given + 1
    /\ UNCHANGED <<dir, hold, go, server, v1, word, started, waiting, saved>>

\* Both are after the switch, with v2 up and every AI held; the script's `lift` gives the word only once v1's homes are saved.
Compare == dir = "whole" /\ waiting' = FALSE /\ UNCHANGED <<dir, owed, hold, go, server, v1, word, started, given, saved>>
Save == dir = "whole" /\ saved' = TRUE /\ UNCHANGED <<dir, owed, hold, go, server, v1, word, started, given, waiting>>
Word == /\ dir = "whole" /\ (saved \/ Mode = "unsaved") /\ go' = TRUE /\ word' = TRUE
        /\ UNCHANGED <<dir, owed, hold, server, v1, started, given, waiting, saved>>

\* The server's look, with the hold there.
Look(stop) ==
    IF go /\ (~owed \/ Mode = "early") /\ (~waiting \/ Mode = "unseen")
    THEN IF stop = "cut"
         THEN /\ server' = "down"
              /\ IF Mode = "unmark" THEN go' = FALSE /\ UNCHANGED hold ELSE hold' = FALSE /\ UNCHANGED go
         ELSE hold' = FALSE /\ go' = FALSE /\ server' = "free"
    ELSE stop = "end" /\ server' = "held" /\ UNCHANGED <<hold, go>>
Open(stop) ==
    /\ dir = "whole" /\ server = "down" /\ v1 = "stopped"
    /\ IF hold THEN Look(stop) ELSE stop = "end" /\ server' = "free" /\ UNCHANGED <<hold, go>>
    /\ UNCHANGED <<dir, owed, v1, word, started, given, waiting, saved>>
Tick(stop) ==
    /\ server = "held" /\ Look(stop) /\ UNCHANGED <<dir, owed, v1, word, started, given, waiting, saved>>
Close == server # "down" /\ server' = "down" /\ UNCHANGED <<dir, owed, hold, go, v1, word, started, given, waiting, saved>>

May == server = "free" \/ (Mode = "eager" /\ server = "held")
Start == May /\ started' = TRUE /\ UNCHANGED <<dir, owed, hold, go, server, v1, word, given, waiting, saved>>

\* The way back: v2's state is put aside whole, and v1 started.
Back ==
    /\ dir # "none" /\ (server = "down" \/ Mode = "live")
    /\ dir' = "none" /\ owed' = FALSE /\ hold' = FALSE /\ go' = FALSE /\ v1' = "running"
    /\ word' = FALSE /\ started' = FALSE /\ given' = 0 /\ waiting' = FALSE /\ saved' = FALSE /\ UNCHANGED server
StopV1 == v1 = "running" /\ v1' = "stopped" /\ UNCHANGED <<dir, owed, hold, go, server, word, started, given, waiting, saved>>

Next == \/ \E s \in {"cut", "end"} : Import(s) \/ Release(s) \/ Open(s) \/ Tick(s)
        \/ \E w \in {"import", "open", "release"} : Refused(w)
        \/ Compare \/ Save \/ Clear \/ Word \/ Close \/ Start \/ Back \/ StopV1
Spec == Init /\ [][Next]_vars

TypeOK == /\ dir \in {"none", "partial", "whole"} /\ server \in {"down", "held", "free"} /\ v1 \in {"stopped", "running"}
          /\ {owed, hold, go, word, started, waiting, saved} \subseteq BOOLEAN /\ given \in 0..1
\* No AI starts before the person's word, nor while anything of v1's is held back from it.
Asked == started => word
NothingOwed == started => ~owed
\* Nor before the conversations it goes on in are known to be whole, and v1's own are saved.
Whole == started => ~waiting
Kept == started => saved
\* What v1 owed is given once.
Once == given <= 1 /\ (dir = "whole" => owed = (given = 0))
\* v1 and v2 never run at once.
OneRuns == v1 = "running" => server = "down"
\* A word is not lost: until it ends the hold its file is there.
WordKept == word /\ hold => go
\* No server that starts AIs has a hold; and one that ended does not come back.
HeldOrFree == server = "free" => ~hold
ForGood == [][dir = "whole" /\ dir' = "whole" /\ ~hold => ~hold']_vars
=============================================================================
