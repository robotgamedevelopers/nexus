--------------------------- MODULE ImportedMemory ---------------------------
\* Where an AI's memory is once an import brought it (app/engine/imported_memory.cpp imported_memory_dir).
\*
\* What is on disk is the whole state: the directory in v2's own state (staged), which homes are there, <home>/working-
\* memory in each home the AI may be given (place), and the place recorded in the mark. The server is one thread; a move
\* is two steps, the record and the rename, and the server may end between them ("recorded"). The roster may name another
\* home, or none, at any open. Outside the server: the person moves a home with what is in it, makes one again, or puts a
\* directory of somebody else's at a place; the AI writes or removes its memory. Not modelled: somebody else's directory
\* at the very place recorded, which nothing tells from the memory.
EXTENDS Naturals

CONSTANTS Homes, Mode   \* Mode "right", or a planted defect: "follow", "exists", "over", "stay"

VARIABLES
    staged,    \* "notes" | "empty" | "none"
    there,     \* the homes that are directories now
    place,     \* [Homes -> "none" | "empty" | "other" | "notes"]
    record,    \* a home, or "-"
    home,      \* the home ais.json names now, or "-"
    kept,      \* the notes were neither removed by the AI nor given up (Adopt)
    used       \* where the memory is, by the last open: "staged", a home, or "-" (it did not say, or things changed since)

vars == <<staged, there, place, record, home, kept, used>>

\* The memory still to be moved is in v2's own directory. "exists": a directory there is taken for it, notes or not.
Staged == staged = "notes" \/ (Mode = "exists" /\ staged = "empty")
Free(h) == place[h] \in {"none", "empty"} \/ (Mode = "over" /\ place[h] = "other")
Moved == IF Mode = "follow" /\ home # "-" THEN home ELSE record
Holds(h) == place[h] \in {"notes", "other"}

\* The three answers once the notes are not in v2's own directory. Use(h): it is there, made when it is not.
Use(h) ==
    /\ used' = h /\ UNCHANGED staged
    /\ place' = [place EXCEPT ![h] = IF @ = "none" /\ h \in there THEN "empty" ELSE @]
UseStaged ==
    /\ used' = "staged" /\ UNCHANGED place
    /\ staged' = IF staged = "none" THEN "empty" ELSE staged

\* Nothing where the server put it, and something in the home named now: that is the memory. Files of somebody else's
\* there are taken for it, which gives up notes that are in neither place.
Adopt == /\ Use(home) /\ record' = home
         /\ kept' = (kept /\ place[home] = "notes")
Keep == UNCHANGED <<record, kept>>

Open(stop) ==
    /\ UNCHANGED <<there, home>>
    /\ IF Staged
       THEN /\ UNCHANGED kept
            /\ IF home # "-" /\ Free(home)
                THEN /\ record' = home
                     /\ IF stop = "recorded"
                        THEN used' = "-" /\ UNCHANGED <<staged, place>>
                        ELSE IF home \in there
                        THEN /\ used' = home /\ staged' = "none"
                             /\ place' = [place EXCEPT ![home] = staged]
                        ELSE used' = "staged" /\ UNCHANGED <<staged, place>>
                ELSE stop = "end" /\ used' = "staged" /\ UNCHANGED <<staged, place, record>>
       ELSE /\ stop = "end"
            /\ IF Moved = "-" THEN UseStaged /\ Keep
               ELSE IF Holds(Moved) \/ Mode = "stay" THEN Use(Moved) /\ Keep
               ELSE IF home # "-" /\ home # Moved /\ Holds(home) THEN Adopt
               ELSE IF Moved \in there \/ home = Moved THEN Use(Moved) /\ Keep
               ELSE IF home = "-" THEN UseStaged /\ Keep
               ELSE IF home \in there THEN Use(home) /\ record' = home /\ UNCHANGED kept
               ELSE Use(Moved) /\ Keep

SetHome(h) == home' = h /\ used' = "-" /\ UNCHANGED <<staged, there, place, record, kept>>
\* The person moves home h, or what is in it (left), to g.
Carry(h, g, left) ==
    /\ h # g /\ h \in there /\ place[h] \in {"notes", "empty"} /\ place[g] = "none"
    /\ place' = [place EXCEPT ![h] = "none", ![g] = place[h]]
    /\ there' = IF left THEN there \cup {g} ELSE (there \cup {g}) \ {h}
    /\ used' = "-" /\ UNCHANGED <<staged, record, home, kept>>
MakeHome(h) == h \notin there /\ there' = there \cup {h} /\ UNCHANGED <<staged, place, record, home, kept, used>>
\* Something else makes a directory with files of its own where there is none.
Other(h) == h \in there /\ h # record /\ place[h] = "none" /\ place' = [place EXCEPT ![h] = "other"]
            /\ UNCHANGED <<staged, there, record, home, kept, used>>
\* An empty directory appears again in v2's own state.
Remake == staged = "none" /\ staged' = "empty" /\ UNCHANGED <<there, place, record, home, kept, used>>
\* The AI removes the memory it was given, whole.
Remove ==
    /\ UNCHANGED <<there, record, home, used>>
    /\ CASE used = "staged" /\ staged = "notes" ->
              staged' = "none" /\ kept' = FALSE /\ UNCHANGED place
         [] used \in Homes /\ place[used] = "notes" ->
              place' = [place EXCEPT ![used] = "none"] /\ kept' = FALSE /\ UNCHANGED staged
         [] OTHER -> FALSE

Init == /\ staged = "notes" /\ there = Homes /\ place = [h \in Homes |-> "none"] /\ record = "-" /\ home = "-"
        /\ kept = TRUE /\ used = "-"
Next == \/ \E s \in {"recorded", "end"} : Open(s)
        \/ \E h \in Homes \cup {"-"} : SetHome(h)
        \/ \E h, g \in Homes, left \in BOOLEAN : Carry(h, g, left)
        \/ \E h \in Homes : Other(h) \/ MakeHome(h)
        \/ Remake \/ Remove
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ staged \in {"notes", "empty", "none"} /\ there \subseteq Homes
    /\ place \in [Homes -> {"none", "empty", "other", "notes"}]
    /\ \A h \in Homes \ there : place[h] = "none"
    /\ record \in Homes \cup {"-"} /\ home \in Homes \cup {"-"} /\ kept \in BOOLEAN
    /\ used \in Homes \cup {"-", "staged"}

At(d) == IF d = "staged" THEN staged ELSE place[d]
\* One memory: until the AI removes it, there is exactly one, and an open that says where it is says where the notes are,
\* as long as they are where the server put them or in the home ais.json names. (A home moved to a place ais.json does not
\* name yet cannot be found; it is, once ais.json names it.)
One == {d \in Homes \cup {"staged"} : At(d) = "notes"}
Findable == One \cap {"staged", record, home} # {}
MemoryKept == kept => \E d \in One : One = {d}
MemoryFound == kept /\ used # "-" /\ Findable => At(used) = "notes"
\* Nobody else's directory is taken for it while it can be found, or written over.
NotOthers == kept /\ Findable /\ used \in Homes => place[used] # "other"
OthersKept == [][\A h \in Homes : place[h] = "other" => place'[h] = "other"]_vars
=============================================================================
