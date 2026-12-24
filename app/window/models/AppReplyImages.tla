--------------------------- MODULE AppReplyImages ---------------------------
\* The window's record of the images AI replies name by path (app/window/transcript.h ReplyImageCache), v1.0.80's
\* models/ReplyImages.tla over v2's code. Each image (a session and a path, here a Ref) is a slot: none, wanted (drawn, not asked), fetching
\* (asked of the server over sync.blob), shown, or refused with a reason. The server is the environment: for an image it
\* may send (Allowed: under the session's working directory, a real image) it answers with the image; for any image
\* it may refuse, the link may be lost before the answer (unreached), or what arrives may not be an image (garbage: damaged, or a server
\* that is not this one). The window checks the bytes again, asks at most MaxInFlight at once, and gives up on an
\* unreachable server after MaxTries asks, so every image drawn ends shown or refused: never a silent nothing.
\* A shown or refused slot may be let go (trim) and drawn, so asked, again.
\*
\* Fault names a broken window, for the reversed witnesses: "no-recheck" shows what arrives unchecked, "no-cap"
\* asks without the cap, "endless-retry" asks an unreachable server again forever.
EXTENDS Naturals, FiniteSets

CONSTANTS Refs, Allowed, MaxInFlight, MaxTries, Fault

States == {"none", "wanted", "fetching", "shown", "refused"}
Kinds == {"image", "garbage", "refused", "unreached"}

VARIABLES slot, tries, given
vars == <<slot, tries, given>>

TypeOK == /\ slot \in [Refs -> States]
          /\ tries \in [Refs -> 0..MaxTries]
          /\ given \in [Refs -> Kinds \cup {"nothing"}]

Init == /\ slot = [r \in Refs |-> "none"]
        /\ tries = [r \in Refs |-> 0]
        /\ given = [r \in Refs |-> "nothing"]

Flying == {r \in Refs : slot[r] = "fetching"}

\* The view draws the image's place.
Draw(r) == /\ slot[r] = "none"
           /\ slot' = [slot EXCEPT ![r] = "wanted"]
           /\ UNCHANGED <<tries, given>>

\* The host asks for a set of wanted images at once (ReplyImageCache::issue_fetches).
Issue(S) == /\ S # {}
            /\ \A r \in S : slot[r] = "wanted"
            /\ Fault = "no-cap" \/ Cardinality(Flying \cup S) <= MaxInFlight
            /\ slot' = [r \in Refs |-> IF r \in S THEN "fetching" ELSE slot[r]]
            /\ UNCHANGED <<tries, given>>

\* What the server and the link may answer for r: the image only if the server may send it.
May(r, kind) == kind = "image" => r \in Allowed

\* An ask ends (ReplyImageCache::deliver_blob, deliver_refusal, deliver_unreachable).
Answer(r, kind) ==
    /\ slot[r] = "fetching"
    /\ May(r, kind)
    /\ given' = [given EXCEPT ![r] = kind]
    /\ CASE kind = "image" ->
              /\ slot' = [slot EXCEPT ![r] = "shown"] /\ UNCHANGED tries
         [] kind = "garbage" ->
              /\ slot' = [slot EXCEPT ![r] = IF Fault = "no-recheck" THEN "shown" ELSE "refused"]
              /\ UNCHANGED tries
         [] kind = "refused" ->
              /\ slot' = [slot EXCEPT ![r] = "refused"] /\ UNCHANGED tries
         [] kind = "unreached" ->
              IF Fault = "endless-retry"
              THEN /\ slot' = [slot EXCEPT ![r] = "wanted"] /\ UNCHANGED tries
              ELSE /\ tries' = [tries EXCEPT ![r] = @ + 1]
                   /\ slot' = [slot EXCEPT ![r] = IF tries[r] + 1 < MaxTries THEN "wanted" ELSE "refused"]

\* Images let go (ReplyImageCache::trim): shown or refused only, never one asked for.
Evict(S) == /\ S # {}
            /\ \A r \in S : slot[r] \in {"shown", "refused"}
            /\ slot' = [r \in Refs |-> IF r \in S THEN "none" ELSE slot[r]]
            /\ tries' = [r \in Refs |-> IF r \in S THEN 0 ELSE tries[r]]
            /\ given' = [r \in Refs |-> IF r \in S THEN "nothing" ELSE given[r]]

Next == \/ \E r \in Refs : Draw(r)
        \/ \E S \in SUBSET Refs : Issue(S)
        \/ \E r \in Refs, kind \in Kinds : Answer(r, kind)
        \/ \E S \in SUBSET Refs : Evict(S)

\* Fair: the host keeps asking (in the order wanted, so none is passed over for ever), and each ask ends. Nothing forces a draw or a trim.
Spec == /\ Init /\ [][Next]_vars
        /\ \A r \in Refs : SF_vars(Issue({r}))
        /\ \A r \in Refs : WF_vars(\E kind \in Kinds : Answer(r, kind))

\* Only what the server could send, as an image that came as one, is ever shown.
ShownOnlyAllowed == \A r \in Refs : slot[r] = "shown" => r \in Allowed /\ given[r] = "image"
InFlightBound == Cardinality(Flying) <= MaxInFlight
TriesBound == \A r \in Refs : tries[r] <= MaxTries
\* Every image drawn ends shown or refused: its place never shows nothing for ever.
NeverSilent == \A r \in Refs : slot[r] = "wanted" ~> slot[r] \in {"shown", "refused"}
=============================================================================
