--------------------------- MODULE ImportedMemory ---------------------------
\* Where an AI's memory is once an import brought it (app/engine/imported_memory.cpp imported_memory_dir).
\*
\* What is on disk is the whole state: the directory in v2's own state (staged), which homes are there, <home>/working-
\* memory in each home the AI may be given (place), what a home that is away holds (away: a disk not mounted), and the
\* mark's places, the one it is in first. The server is one thread; a move is two steps, the mark and the rename, and the
\* server may end between them ("recorded"). The roster may name another home, or none, at any open. Outside the server: the
\* person moves a home with what is in it, takes one away and brings it back, makes one again, or puts a directory of
\* somebody else's at a place; the AI writes a memory where it was given an empty one, or removes it.
\* Not modelled (the unit tests have them): a link, a place or a mark that cannot be read or written, a rename to another
\* volume, a driver handed over (nothing moves then), a copy of a home. The disk's own order at a power loss is not
\* either: the code syncs the mark before it renames.
EXTENDS Naturals, Sequences

CONSTANTS Homes, Disks, \* Disks: the homes that may go away and come back
          Mode          \* "right", or a planted defect: "follow", "exists", "over", "stay", "jump", "forget", "silent", "share"

VARIABLES
    staged,    \* "notes" | "own" | "empty" | "none". "notes": what v1 brought. "own": what the AI wrote since, elsewhere
    there,     \* the homes that are directories now
    place,     \* [Homes -> "none" | "empty" | "other" | "own" | "notes"]
    away,      \* [Homes -> what the home's place holds while it is away, or "-" when it is not]
    mark,      \* the places recorded, the memory's first
    home,      \* the home ais.json names now, or "-"
    kept,      \* the AI did not remove the notes
    used,      \* where the memory is, by the last open: "staged", a home, or "-" (it did not say, or things changed since)
    said,      \* and whether a line named another place that has something in it too
    ever,      \* every place a mark ever named (the model's own: the code has the mark alone)
    theirs     \* the homes that are another AI's now

vars == <<staged, there, place, away, mark, home, kept, used, said, ever, theirs>>

Something == {"notes", "own", "other"}
Holds(h) == place[h] \in Something
\* No place of another AI's is taken. "share": whatever is there.
Mine(h) == h \notin theirs \/ Mode = "share"
\* The memory still to be moved is in v2's own directory. "exists": a directory there is taken for it, notes or not.
Staged == staged \in Something \/ (Mode = "exists" /\ staged = "empty")
Free(h) == Mine(h) /\ (place[h] \in {"none", "empty"} \/ (Mode = "over" /\ place[h] = "other"))
Marked == {mark[i] : i \in 1..Len(mark)}
\* h in front of the others. "forget": the places before are not kept.
First(h) == IF Mode = "forget" THEN <<h>> ELSE <<h>> \o SelectSeq(mark, LAMBDA p : p # h)
\* The first of the mark's places before this one that holds something.
Before == {i \in 2..Len(mark) : Holds(mark[i]) /\ Mine(mark[i])}
Back == mark[CHOOSE i \in Before : \A j \in Before : i <= j]

Says(u) == said' = (Mode # "silent" /\ \E h \in ({mark'[i] : i \in 1..Len(mark')} \cup {home}) \ ({"-", u} \cup theirs) :
                                              place'[h] \in Something)
\* The answers once nothing is to be moved. Use(h): it is there, made when it is not.
Use(h) ==
    /\ used' = h /\ UNCHANGED staged
    /\ place' = [place EXCEPT ![h] = IF @ = "none" /\ h \in there THEN "empty" ELSE @]
UseStaged ==
    /\ used' = "staged" /\ UNCHANGED place
    /\ staged' = IF staged = "none" THEN "empty" ELSE staged
Found ==
    LET cur == Head(mark) IN
    IF Mode = "follow" /\ home # "-" THEN Use(home) /\ UNCHANGED mark
    ELSE IF Mode = "jump" /\ home # "-" /\ Holds(home) THEN Use(home) /\ mark' = First(home)
    ELSE IF Holds(cur) \/ Mode = "stay" THEN Use(cur) /\ UNCHANGED mark
    ELSE IF Before # {} THEN Use(Back) /\ mark' = First(Back)
    ELSE IF home # "-" /\ Holds(home) /\ Mine(home) THEN Use(home) /\ mark' = First(home)
    ELSE IF cur \in there THEN Use(cur) /\ UNCHANGED mark
    ELSE IF home = "-" THEN UseStaged /\ UNCHANGED mark
    ELSE IF home \in there /\ Mine(home) THEN Use(home) /\ mark' = First(home)
    ELSE Use(cur) /\ UNCHANGED mark

Open(stop) ==
    /\ UNCHANGED <<there, away, home, kept>>
    /\ IF Staged
       THEN IF home # "-" /\ Free(home)
            THEN /\ mark' = First(home)
                 /\ IF stop = "recorded"
                    THEN used' = "-" /\ said' = FALSE /\ UNCHANGED <<staged, place>>
                    ELSE IF home \in there
                    THEN /\ used' = home /\ staged' = "none"
                         /\ place' = [place EXCEPT ![home] = staged] /\ Says(home)
                    ELSE used' = "staged" /\ UNCHANGED <<staged, place>> /\ Says("staged")
            ELSE stop = "end" /\ used' = "staged" /\ UNCHANGED <<staged, place, mark>> /\ Says("staged")
       ELSE /\ stop = "end"
            /\ IF mark = <<>> THEN UseStaged /\ UNCHANGED mark ELSE Found
            /\ Says(used')

SetHome(h) == home' = h /\ used' = "-" /\ said' = FALSE /\ UNCHANGED <<staged, there, place, away, mark, kept>>
\* The person moves home h, or what is in it (left), to g.
Carry(h, g, left) ==
    /\ h # g /\ h \in there /\ place[h] \in {"notes", "own", "empty"} /\ place[g] = "none" /\ g \notin theirs
    /\ place' = [place EXCEPT ![h] = "none", ![g] = place[h]]
    /\ there' = IF left THEN there \cup {g} ELSE (there \cup {g}) \ {h}
    /\ used' = "-" /\ said' = FALSE /\ UNCHANGED <<staged, away, mark, home, kept>>
GoAway(h) ==
    /\ h \in Disks \cap there /\ away[h] = "-"
    /\ away' = [away EXCEPT ![h] = place[h]] /\ place' = [place EXCEPT ![h] = "none"] /\ there' = there \ {h}
    /\ used' = "-" /\ said' = FALSE /\ UNCHANGED <<staged, mark, home, kept>>
ComeBack(h) ==
    /\ h \notin there /\ away[h] # "-"
    /\ away' = [away EXCEPT ![h] = "-"] /\ place' = [place EXCEPT ![h] = away[h]] /\ there' = there \cup {h}
    /\ used' = "-" /\ said' = FALSE /\ UNCHANGED <<staged, mark, home, kept>>
MakeHome(h) == h \notin there /\ there' = there \cup {h}
               /\ UNCHANGED <<staged, place, away, mark, home, kept, used, said>>
\* Something else makes a directory with files of its own where there is none.
Other(h) == h \in there /\ h \notin Marked /\ place[h] = "none" /\ place' = [place EXCEPT ![h] = "other"]
            /\ used' = "-" /\ said' = FALSE /\ UNCHANGED <<staged, there, away, mark, home, kept>>
\* An empty directory appears again in v2's own state.
Remake == staged = "none" /\ staged' = "empty" /\ UNCHANGED <<there, place, away, mark, home, kept, used, said>>
\* The AI, given an empty memory, writes one; or removes the one it was given, whole.
Write ==
    /\ UNCHANGED <<there, away, mark, home, kept, used, said>>
    /\ CASE used = "staged" /\ staged = "empty" -> staged' = "own" /\ UNCHANGED place
         [] used \in Homes /\ place[used] = "empty" -> place' = [place EXCEPT ![used] = "own"] /\ UNCHANGED staged
         [] OTHER -> FALSE
Remove ==
    /\ used' = "-" /\ said' = FALSE /\ UNCHANGED <<there, away, mark, home>>
    /\ CASE used = "staged" /\ staged \in {"notes", "own"} ->
              staged' = "none" /\ kept' = (kept /\ staged # "notes") /\ UNCHANGED place
         [] used \in Homes /\ place[used] \in {"notes", "own"} ->
              place' = [place EXCEPT ![used] = "none"] /\ kept' = (kept /\ place[used] # "notes") /\ UNCHANGED staged
         [] OTHER -> FALSE

Init == /\ staged = "notes" /\ there = Homes /\ place = [h \in Homes |-> "none"] /\ away = [h \in Homes |-> "-"]
        /\ mark = <<>> /\ home = "-" /\ kept = TRUE /\ used = "-" /\ said = FALSE /\ ever = {}
        /\ theirs = {}
\* The person gives another AI a home this one's memory is not in: from then on it is that AI's.
Give(h) == /\ h \notin theirs /\ h # used /\ (mark # <<>> => h # Head(mark))
           /\ {place[h], away[h]} \cap {"notes", "own"} = {} /\ theirs' = theirs \cup {h}
           /\ used' = "-" /\ said' = FALSE /\ UNCHANGED <<staged, there, place, away, mark, home, kept>>
Records == ever' = ever \cup {mark'[i] : i \in 1..Len(mark')}
Own ==
        \/ \E s \in {"recorded", "end"} : Open(s)
        \/ \E h \in Homes \cup {"-"} : SetHome(h)
        \/ \E h, g \in Homes, left \in BOOLEAN : Carry(h, g, left)
        \/ \E h \in Homes : Other(h) \/ MakeHome(h) \/ GoAway(h) \/ ComeBack(h)
        \/ Remake \/ Write \/ Remove
Act == (Own /\ UNCHANGED theirs) \/ \E h \in Homes : Give(h)
Next == Act /\ Records
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ staged \in {"notes", "own", "empty", "none"} /\ there \subseteq Homes
    /\ place \in [Homes -> {"none", "empty"} \cup Something] /\ away \in [Homes -> {"-", "none", "empty"} \cup Something]
    /\ \A h \in Homes \ there : place[h] = "none"
    /\ mark \in UNION {[1..n -> Homes] : n \in 0..3} /\ \A i, j \in 1..Len(mark) : mark[i] = mark[j] => i = j
    /\ home \in Homes \cup {"-"} /\ kept \in BOOLEAN /\ used \in Homes \cup {"-", "staged"} /\ said \in BOOLEAN

At(d) == IF d = "staged" THEN staged ELSE place[d]
\* The notes are never lost or doubled: until the AI removes them they are in exactly one place.
Copies == {<<"at", d>> : d \in {e \in Homes \cup {"staged"} : At(e) = "notes"}}
          \cup {<<"away", h>> : h \in {g \in Homes : away[g] = "notes"}}
NotesKept == kept => \E c \in Copies : Copies = {c}
\* An open that says where the memory is says where the notes are, when they are where the server ever put them or in the home
\* ais.json names; unless the AI has another memory by then (it wrote one while they could not be found, or was given
\* somebody else's directory), and then a line named the notes' place too.
NotesFound == \A d \in ({"staged", home} \cup ever) \ {"-"} :
    used # "-" /\ At(d) = "notes" => used = d \/ (At(used) \in {"own", "other"} /\ said)
\* Nothing is taken or left while the memory has something in it: it stays where it is.
Stays == [][used' # "-" /\ used' # used /\ ~Staged /\ mark # <<>> /\ Holds(Head(mark)) => used' = Head(mark)]_vars
\* Another AI's place is never this one's memory.
NotTheirs == used \notin theirs
\* Nobody else's directory is written over.
OthersKept == [][\A h \in Homes : "other" \in {place[h], away[h]} => "other" \in {place'[h], away'[h]}]_vars
=============================================================================
