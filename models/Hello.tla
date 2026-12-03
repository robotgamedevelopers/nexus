------------------------------- MODULE Hello -------------------------------
(***************************************************************************)
(* The wire version: what a window and nexus-server decide from each      *)
(* other's Hello when the window asks for a session (src/sync/formats.h:  *)
(* refusalOfWindow, which the server runs, refusalOfServer, which the     *)
(* window runs, sideToUpdate and linkFormat; src/server/server.cpp and    *)
(* src/link/client.cpp call them).                                        *)
(*                                                                         *)
(* A release is one build of nexus, a window and a server, numbered in    *)
(* the order they were made. Each states a Hello: its format (Proto), the *)
(* oldest server its window works with (WFloor: the window's min_peer)    *)
(* and the oldest window its server serves (SFloor: the server's          *)
(* min_peer). Adds[r] is the action kinds release r's window may send     *)
(* that no release before it carried out: a server of release r carries  *)
(* out every kind up to r, and reads a later one as unknown and drops it  *)
(* (schema's read rule: skipped and counted).                             *)
(*                                                                         *)
(* The person deploys any release on either side, in either direction     *)
(* (Deploy); the window then asks for a session (Connect). Each end       *)
(* refuses when the other's proto is below its own floor, in one line     *)
(* that names the end to update; otherwise they link at the older proto.  *)
(*                                                                         *)
(* The design law the code holds (formats.cpp's static_assert on schema's *)
(* build version, kStateFormat's comment): a release that adds a kind the  *)
(* server must carry out raises the format, and its window's floor is the *)
(* first format that carries out all it sends (kActsFormat). A release may *)
(* also raise the format for what reads through (format 7: a queue over    *)
(* several frames); its floor then stays where it was, below its own       *)
(* format, and it links with the release before it at that release's      *)
(* format. A server's floor (SFloor) may rise to retire old windows       *)
(* (formats 1 to 5, 2026-12-01), but never past the format of the release *)
(* before it: a live server swap leaves that release's windows linked to  *)
(* the new server. The instances assume it; the witnesses break it.       *)
(*                                                                         *)
(* State:                                                                  *)
(*   w, s     the releases the window and the server run                  *)
(*   outcome  none (not asked since the last deploy), linked or refused   *)
(*   side     with refused: the end to update (sideToUpdate)              *)
(*   said     with refused: the end the refusal's line names              *)
(*   format   with linked: the link's format                              *)
(*                                                                         *)
(* Properties:                                                             *)
(*   NoSilentDrop  a link is made only to a server that carries out every *)
(*                 kind the window may send                               *)
(*   NamesOlder    a refusal names the older end, the one to update       *)
(*   Agreed        the line names the end sideToUpdate names              *)
(*   SameLinks     a window and a server of one release always link      *)
(*   NeededOnly    a window refuses a server only where a link would      *)
(*                 drop a kind (compatible but different releases link)   *)
(*   SwapLinks     a window of one release links to the server of the     *)
(*                 next: what a live server swap leaves connected         *)
(*   OlderFormat   a link speaks the older of the two formats             *)
(*   LinkWithinBounds  a link's format is within both ends': no higher    *)
(*                 than either's own, no lower than either's floor       *)
(*   Decides       every ask is answered                                  *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Releases, Proto, WFloor, SFloor, Adds

VARIABLES w, s, outcome, side, said, format
vars == <<w, s, outcome, side, said, format>>

Ends == {"none", "window", "server"}

\* What release r's window may send, and what its server carries out.
Sends(r) == UNION {Adds[i] : i \in {j \in Releases : j <= r}}
Knows(r) == Sends(r)

Min(a, b) == IF a < b THEN a ELSE b

\* The end to update, or none (sideToUpdate): the window when its proto is below the server's floor, the server
\* when its proto is below the window's. refusalOfWindow and refusalOfServer refuse exactly then.
SideOf(win, srv) ==
    IF Proto[win] < SFloor[srv] THEN "window"
    ELSE IF Proto[srv] < WFloor[win] THEN "server"
    ELSE "none"

Init ==
    /\ w \in Releases
    /\ s \in Releases
    /\ outcome = "none"
    /\ side = "none"
    /\ said = "none"
    /\ format = 0

\* The person installs another release on either end (or both); the window asks again.
Deploy(win, srv) ==
    /\ <<win, srv>> # <<w, s>>
    /\ w' = win
    /\ s' = srv
    /\ outcome' = "none"
    /\ side' = "none"
    /\ said' = "none"
    /\ format' = 0

\* The window asks for a session: the server decides on the window's Hello (and refuses a server below the window's
\* floor too, so the window hears it at once), then the window on the server's.
Connect ==
    /\ outcome = "none"
    /\ LET end == SideOf(w, s) IN
        IF end = "none"
        THEN /\ outcome' = "linked"
             /\ format' = Min(Proto[w], Proto[s])
             /\ side' = "none"
             /\ said' = "none"
        ELSE /\ outcome' = "refused"
             /\ side' = end
             /\ said' = end
             /\ format' = 0
    /\ UNCHANGED <<w, s>>

Next == Connect \/ \E win, srv \in Releases : Deploy(win, srv)

Spec == Init /\ [][Next]_vars /\ WF_vars(Connect)

TypeOK ==
    /\ w \in Releases
    /\ s \in Releases
    /\ outcome \in {"none", "linked", "refused"}
    /\ side \in Ends
    /\ said \in Ends
    /\ format \in Nat

NoSilentDrop == outcome = "linked" => Sends(w) \subseteq Knows(s)

NamesOlder ==
    outcome = "refused" =>
        /\ side # "none"
        /\ side = "server" => s < w
        /\ side = "window" => w < s

Agreed == said = side

SameLinks == (w = s /\ outcome # "none") => outcome = "linked"

NeededOnly == (outcome = "refused" /\ side = "server") => ~(Sends(w) \subseteq Knows(s))

\* A live server swap puts the next release on the server while the windows stay on theirs: they must link.
SwapLinks == (outcome # "none" /\ s = w + 1) => outcome = "linked"

OlderFormat == outcome = "linked" => format = Min(Proto[w], Proto[s])

\* A link never speaks above either end's format (one it cannot read) nor below either end's floor (one that drops a
\* kind the window sends, or a state the server must write in full).
LinkWithinBounds ==
    outcome = "linked" =>
        /\ format <= Proto[w] /\ format <= Proto[s]
        /\ format >= WFloor[w] /\ format >= SFloor[s]

Decides == []<>(outcome # "none")

\* The format of the newest release up to r that added a kind: the first format that carries out all r's window sends.
Acts(r) == LET q == CHOOSE q \in {j \in Releases : j <= r /\ Adds[j] # {}} :
                        \A j \in Releases : j <= r /\ Adds[j] # {} => j <= q
           IN Proto[q]

\* The design law, which the instances assume: the format never goes down, a release that adds a kind raises it, the
\* window's floor is the first format that carries out all it sends (its own, or below it when the format rose for
\* what reads through), and each server serves its own window and the windows of the release before it (SwapLinks); a
\* server's floor never goes down.
Law ==
    /\ \A r \in Releases : WFloor[r] = Acts(r) /\ WFloor[r] <= Proto[r] /\ SFloor[r] <= Proto[r]
    /\ \A r \in Releases : \A q \in Releases :
        q = r + 1 => SFloor[q] <= Proto[r] /\ SFloor[q] >= SFloor[r]
    /\ \A r \in Releases : \A q \in Releases :
        q = r + 1 => (Adds[q] # {} => Proto[q] > Proto[r]) /\ Proto[q] >= Proto[r]
=============================================================================
