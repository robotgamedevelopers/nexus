------------------------ MODULE AppTranscriptGrowth ------------------------
(* Port piece D1: the reply an AI is still writing is stored and sent by change. Its text is pieces 1..K
   (session_transcript_growth records), each what one publish added; the head counts them
   (app/sync/transcript_log.cpp plan_growth, read_transcript_growth). AppTranscript.tla has the
   sealed entries; this is the open one alone.

   A publish compares the reply with what the log remembers (cache, or the store when it remembers
   nothing). Text that only grew is one piece more, holding what it grew by; text changed anywhere
   else is written again as piece 1 and the pieces after it are erased. When the reply is sealed or
   another begins in the same step, the new one starts at piece 1 again. The window that folds peer
   talk is not sent a peer turn's pieces, and its head counts none, so a piece it still holds from
   an earlier reply is never read.

   The arithmetic is the code's: K pieces at 1..K, at most Cap bytes, so K <= Cap; Cap is 3.

   Invariants:
     StoreReads   the store's pieces 1..K, joined, are the published text
     NoStray      no piece stands past K
     CacheTruth   the log's memory, when it has one, is what the store holds
     OnlyNew      a publish of text that only grew writes the bytes it grew by, and no others
     WindowReads  at every position a window has applied, it reads the text of that position as its
                  view shows it
   Reversed witnesses (witnesses/WAppTranscriptGrowth*.cfg), each refused by the invariant named:
     noprefix     longer text is taken for grown text without comparing    StoreReads
     noerase      pieces of a longer, older text are left                  NoStray
     stalecache   a failed commit leaves the planned state in memory       CacheTruth
     whole        the whole text is written on every publish               OnlyNew
     readall      a window joins every piece it holds                      WindowReads *)
EXTENDS Naturals, Sequences

CONSTANTS Cap, Chars, MaxTx, Views, Bug

Pos == 1..Cap
None == [peer |-> FALSE, text |-> <<>>]
NoPieces == [i \in Pos |-> None]
Nothing == [k |-> 0, text |-> <<>>, peer |-> FALSE]
NoMemory == [k |-> 99, text |-> <<>>, peer |-> FALSE]

VARIABLES text, peer,   \* the driver's growing reply
          pieces, head, \* the store: head = [k, text (what 1..k join to, for comparing), peer]
          cache, log, win, wrote

vars == <<text, peer, pieces, head, cache, log, win, wrote>>

RECURSIVE Join(_, _)
Join(p, k) == IF k = 0 THEN <<>> ELSE Join(p, k - 1) \o p[k].text

Prefix(a, b) == Len(a) <= Len(b) /\ SubSeq(b, 1, Len(a)) = a
Base == IF cache = NoMemory THEN head ELSE cache

\* plan_growth against base c: the pieces put, those erased, and the new count.
Grew(c) ==
    /\ c.k # 0
    /\ c.peer = peer
    /\ Len(text) >= Len(c.text)
    /\ Bug = "noprefix" \/ Prefix(c.text, text)
Plan(c) ==
    IF text = <<>> THEN [k |-> 0, put |-> 0, add |-> <<>>]
    ELSE IF Grew(c) /\ Bug # "whole" THEN
        IF Len(text) = Len(c.text) THEN [k |-> c.k, put |-> 0, add |-> <<>>]
        ELSE [k |-> c.k + 1, put |-> c.k + 1, add |-> SubSeq(text, Len(c.text) + 1, Len(text))]
    ELSE [k |-> 1, put |-> 1, add |-> text]
Erased(c, plan) == IF Bug = "noerase" THEN {} ELSE {i \in Pos : i > plan.k /\ i <= c.k}
New(plan) == [k |-> plan.k, text |-> text, peer |-> IF plan.k = 0 THEN FALSE ELSE peer]

Hidden(view, p) == view = "fold" /\ p
Shown(view, h) == IF Hidden(view, h.peer) THEN Nothing ELSE h

Reads(w) == IF Bug = "readall" THEN Join(w.pieces, Cap) ELSE Join(w.pieces, w.head.k)

Init ==
    /\ text = <<>> /\ peer = FALSE
    /\ pieces = NoPieces /\ head = Nothing
    /\ cache = NoMemory
    /\ log = <<>>
    /\ win = [w \in Views |-> [applied |-> 0, pieces |-> NoPieces, head |-> Nothing, up |-> TRUE]]
    /\ wrote = [only |-> TRUE]

Grow(c) ==
    /\ Len(text) < Cap
    /\ text' = Append(text, c)
    /\ UNCHANGED <<peer, pieces, head, cache, log, win, wrote>>

\* A redaction that reaches back, or a reply sealed and another begun: any other text, of either kind.
Replace(t, p) ==
    /\ t # text \/ p # peer
    /\ text' = t
    /\ peer' = (p /\ t # <<>>)
    /\ UNCHANGED <<pieces, head, cache, log, win, wrote>>

Publish ==
    LET c == Base
        plan == Plan(c)
        gone == Erased(c, plan) IN
    /\ New(plan) # c \/ plan.put # 0
    /\ Len(log) < MaxTx
    /\ plan.k <= Cap
    /\ pieces' = [i \in Pos |-> IF i = plan.put THEN [peer |-> peer, text |-> plan.add]
                                ELSE IF i \in gone THEN None ELSE pieces[i]]
    /\ head' = New(plan)
    /\ cache' = New(plan)
    /\ log' = Append(log, [put |-> plan.put, add |-> plan.add, peer |-> peer, gone |-> gone, head |-> New(plan)])
    /\ wrote' = [only |-> (head.k # 0 /\ head.peer = peer /\ Prefix(head.text, text)) =>
                              Len(plan.add) = Len(text) - Len(head.text)]
    /\ UNCHANGED <<text, peer, win>>

PublishFails ==
    LET plan == Plan(Base) IN
    /\ New(plan) # Base
    /\ cache' = IF Bug = "stalecache" THEN New(plan) ELSE NoMemory
    /\ UNCHANGED <<text, peer, pieces, head, log, win, wrote>>

Forget ==
    /\ cache # NoMemory
    /\ cache' = NoMemory
    /\ UNCHANGED <<text, peer, pieces, head, log, win, wrote>>

Deliver(w) ==
    /\ win[w].up
    /\ win[w].applied < Len(log)
    /\ LET tx == log[win[w].applied + 1] IN
       win' = [win EXCEPT ![w] =
                  [applied |-> @.applied + 1, up |-> TRUE, head |-> Shown(w, tx.head),
                   pieces |-> [i \in Pos |-> IF i = tx.put /\ ~Hidden(w, tx.peer)
                                                 THEN [peer |-> tx.peer, text |-> tx.add]
                                             ELSE IF i \in tx.gone THEN None ELSE @.pieces[i]]]]
    /\ UNCHANGED <<text, peer, pieces, head, cache, log, wrote>>

\* The window is too far behind, or changed its view: the store as it is now, for its view.
Snapshot(w) ==
    /\ win[w].up
    /\ win' = [win EXCEPT ![w] =
                  [applied |-> Len(log), up |-> TRUE, head |-> Shown(w, head),
                   pieces |-> [i \in Pos |-> IF Hidden(w, pieces[i].peer) THEN None ELSE pieces[i]]]]
    /\ UNCHANGED <<text, peer, pieces, head, cache, log, wrote>>

Link(w) ==
    /\ win' = [win EXCEPT ![w].up = ~@]
    /\ UNCHANGED <<text, peer, pieces, head, cache, log, wrote>>

Texts == UNION {[1..n -> Chars] : n \in 0..Cap}

Next ==
    \/ \E c \in Chars : Grow(c)
    \/ \E t \in Texts, p \in BOOLEAN : Replace(t, p)
    \/ Publish \/ PublishFails \/ Forget
    \/ \E w \in Views : Deliver(w) \/ Snapshot(w) \/ Link(w)

Spec == Init /\ [][Next]_vars

StoreReads == Join(pieces, head.k) = head.text
NoStray == \A i \in Pos : i > head.k => pieces[i] = None
CacheTruth == cache # NoMemory => cache = head
OnlyNew == wrote.only
WindowReads ==
    \A w \in Views :
        Reads(win[w]) = IF win[w].applied = 0 THEN <<>> ELSE Shown(w, log[win[w].applied].head).text
=============================================================================
