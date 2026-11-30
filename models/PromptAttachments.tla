-------------------------- MODULE PromptAttachments --------------------------
(***************************************************************************)
(* The prompt's pending attachments (src/attachments.h                     *)
(* nexus::PromptAttachments): what the person pastes that becomes a file   *)
(* (a large text, an image, a clipboard file) waits in a strip above the   *)
(* prompt's text, in paste order, loading, ready or failed. Typing never   *)
(* touches the strip: a load that ends flips its attachment's state and    *)
(* nothing else, so the model has no caret.                                *)
(*                                                                         *)
(*   list       the attachments listed, in paste order: id, tab, state     *)
(*   next       the id the next paste takes (ids rise with each paste)     *)
(*   locked     the client lock is up                                      *)
(*   inflight   the loads running off the frame thread (the environment): *)
(*              each ends once, ready or failed, whatever became of its    *)
(*              attachment meanwhile                                       *)
(*   uploading  the ready attachments a send took, on their way to the     *)
(*              server (FrameHost's upload); one send at a time            *)
(*   delivered  the attachments the server received, in order             *)
(*   gone       the ids the person removed or the lock cancelled           *)
(*   sizes      each paste's size: the most its load can bring, which it   *)
(*              reserves as it is listed                                   *)
(*                                                                         *)
(* The budget: what is held (the ready attachments listed, every load not  *)
(* yet ended, whatever became of its attachment, and what is uploading)    *)
(* never passes Budget. A paste that would take it past is listed failed   *)
(* at once, and its load never runs.                                       *)
(*                                                                         *)
(* Inputs: a paste into a tab, a load's end, the person removing an        *)
(* attachment, the lock and the unlock, a send from a tab (Enter or        *)
(* Command-Enter: the ready ones go; the loading and failed ones stay for  *)
(* the next message), and the upload's end (received, or failed: the       *)
(* attachments go back to the strip in paste order).                       *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets, TLC

CONSTANTS Tabs,         \* the tabs pasted into
          MaxPaste,     \* the bound on pastes, for a finite state space
          Sizes,        \* the sizes a paste may have
          Budget        \* the most held at once

VARIABLES list, next, locked, inflight, uploading, delivered, gone, sizes

vars == <<list, next, locked, inflight, uploading, delivered, gone, sizes>>

States == {"loading", "ready", "failed"}
Ids == 1..MaxPaste
Entry == [id : Ids, tab : Tabs, st : States]

Range(s) == {s[k] : k \in DOMAIN s}
IdsOf(s) == {e.id : e \in Range(s)}
ReadyIdsIn(s) == {e.id : e \in {f \in Range(s) : f.st = "ready"}}
Where(s, P(_)) == SelectSeq(s, P)

\* Two lists in paste order made one, in paste order (PromptAttachments::restore inserts each before the first later id).
RECURSIVE Merge(_, _)
Merge(a, b) ==
    IF a = <<>> THEN b
    ELSE IF b = <<>> THEN a
    ELSE IF Head(a).id < Head(b).id THEN <<Head(a)>> \o Merge(Tail(a), b)
    ELSE <<Head(b)>> \o Merge(a, Tail(b))

RECURSIVE SumOf(_)
SumOf(S) == IF S = {} THEN 0 ELSE LET i == CHOOSE i \in S : TRUE IN sizes[i] + SumOf(S \ {i})

\* What the budget counts: the ready attachments listed, every load in flight, and what is uploading.
Held == SumOf(ReadyIdsIn(list)) + SumOf(inflight) + SumOf(IdsOf(uploading))

TypeOK ==
    /\ list \in Seq(Entry)
    /\ sizes \in Seq(Sizes) /\ Len(sizes) = next - 1
    /\ next \in 1..(MaxPaste + 1)
    /\ locked \in BOOLEAN
    /\ inflight \subseteq Ids
    /\ uploading \in Seq(Entry)
    /\ delivered \in Seq(Entry)
    /\ gone \subseteq Ids

Init ==
    /\ list = <<>>
    /\ next = 1
    /\ locked = FALSE
    /\ inflight = {}
    /\ uploading = <<>>
    /\ delivered = <<>>
    /\ gone = {}
    /\ sizes = <<>>

\* A paste of size s: a loading attachment at the end of the list, its load started, reserving s. One that would take
\* what is held past the budget is listed failed at once, and no load starts. PromptAttachments::begin.
Paste(t, s) ==
    /\ ~locked
    /\ next <= MaxPaste
    /\ sizes' = Append(sizes, s)
    /\ IF Held + s <= Budget
          THEN /\ list' = Append(list, [id |-> next, tab |-> t, st |-> "loading"])
               /\ inflight' = inflight \cup {next}
          ELSE /\ list' = Append(list, [id |-> next, tab |-> t, st |-> "failed"])
               /\ UNCHANGED inflight
    /\ next' = next + 1
    /\ UNCHANGED <<locked, uploading, delivered, gone>>

\* A paste while locked: refused, nothing listed (begin returns 0).
PasteRefused ==
    /\ locked
    /\ UNCHANGED vars

\* A load ends, ready or failed: its attachment changes only if it is still listed as loading and the window is not
\* locked; otherwise the result is dropped. PromptAttachments::finish and fail.
Load(i, ok) ==
    /\ i \in inflight
    /\ inflight' = inflight \ {i}
    /\ list' = IF locked THEN list
               ELSE [k \in DOMAIN list |->
                        IF list[k].id = i /\ list[k].st = "loading"
                            THEN [list[k] EXCEPT !.st = IF ok THEN "ready" ELSE "failed"]
                            ELSE list[k]]
    /\ UNCHANGED <<next, locked, uploading, delivered, gone, sizes>>

\* The person removes an attachment, in any state. PromptAttachments::remove.
Remove(i) ==
    /\ i \in IdsOf(list)
    /\ list' = Where(list, LAMBDA e : e.id # i)
    /\ gone' = gone \cup {i}
    /\ UNCHANGED <<next, locked, inflight, uploading, delivered, sizes>>

\* The lock: every loading attachment cancelled, the rest kept as the draft is. PromptAttachments::lock.
Lock ==
    /\ locked' = TRUE
    /\ list' = Where(list, LAMBDA e : e.st # "loading")
    /\ gone' = gone \cup {e.id : e \in {f \in Range(list) : f.st = "loading"}}
    /\ UNCHANGED <<next, inflight, uploading, delivered, sizes>>

Unlock ==
    /\ locked' = FALSE
    /\ UNCHANGED <<list, next, inflight, uploading, delivered, gone, sizes>>

\* A send from tab t: its ready attachments go, in order; everything else stays, in order. PromptAttachments::take.
Taken(e, t) == e.tab = t /\ e.st = "ready"
Send(t) ==
    /\ uploading = <<>>
    /\ uploading' = Where(list, LAMBDA e : Taken(e, t))
    /\ list' = Where(list, LAMBDA e : ~Taken(e, t))
    /\ UNCHANGED <<next, locked, inflight, delivered, gone, sizes>>

\* The upload's end: received by the server, or failed and listed again in paste order. PromptAttachments::restore.
UploadOk ==
    /\ uploading # <<>>
    /\ delivered' = delivered \o uploading
    /\ uploading' = <<>>
    /\ UNCHANGED <<list, next, locked, inflight, gone, sizes>>

UploadFail ==
    /\ uploading # <<>>
    /\ list' = Merge(list, uploading)
    /\ uploading' = <<>>
    /\ UNCHANGED <<next, locked, inflight, delivered, gone, sizes>>

NextWith(P(_, _), L(_, _), S(_), F) ==
    \/ \E t \in Tabs, s \in Sizes : P(t, s)
    \/ PasteRefused
    \/ \E i \in inflight, ok \in BOOLEAN : L(i, ok)
    \/ \E i \in IdsOf(list) : Remove(i)
    \/ Lock
    \/ Unlock
    \/ \E t \in Tabs : S(t)
    \/ UploadOk
    \/ F

Next == NextWith(Paste, Load, Send, UploadFail)

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties *)

\* No attachment goes to the server unless it was ready when sent.
OnlyReadySent ==
    \A e \in Range(uploading) \cup Range(delivered) : e.st = "ready"

\* Every attachment pasted is in exactly one place: listed, uploading, delivered, or gone (removed or cancelled). A
\* send never loses or duplicates one it carries over.
Count(i) ==
    Cardinality({k \in DOMAIN list : list[k].id = i}) +
    Cardinality({k \in DOMAIN uploading : uploading[k].id = i}) +
    Cardinality({k \in DOMAIN delivered : delivered[k].id = i}) +
    (IF i \in gone THEN 1 ELSE 0)
Conserved ==
    /\ \A i \in 1..(next - 1) : Count(i) = 1
    /\ IdsOf(list) \cup IdsOf(uploading) \cup IdsOf(delivered) \cup gone \subseteq 1..(next - 1)

\* What is held never passes the budget: a paste reserves its size before its load runs, and a load's bytes count
\* until it ends, its attachment removed or cancelled meanwhile or not.
WithinBudget == Held <= Budget

\* The strip keeps paste order, through sends that carry attachments over and uploads that put them back.
InPasteOrder ==
    \A j, k \in DOMAIN list : j < k => list[j].id < list[k].id

\* Nothing is staged while locked: no attachment is listed that was not (or was not on its way and put back), and
\* none becomes ready.
ReadyIds(s) == ReadyIdsIn(s)
StagesOnlyUnlocked ==
    [][locked => /\ IdsOf(list') \subseteq IdsOf(list) \cup IdsOf(uploading)
                 /\ ReadyIds(list') \subseteq ReadyIds(list) \cup ReadyIds(uploading)]_vars

=============================================================================
