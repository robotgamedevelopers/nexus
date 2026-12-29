------------------------ MODULE AppCutMailMixedCases ------------------------
EXTENDS Naturals, Sequences, TLC

\* Each case fixes the input owners, every batch offered to the sink (including
\* rejected batches), and the bodies in each actual driver write. Token 0 is
\* the recovery prompt. The person's token in 8103 has no bus owner.
Cases == 8101..8107

Offer(ids, split) == [ids |-> ids, split |-> split, busy |-> split # "none"]
Wait(ids) == [ids |-> ids, split |-> "none", busy |-> TRUE]
Take(ids) == Offer(ids, "none")

\* The same two bodies exceed the line limit together on cold replay,
\* steering an open turn, and opening an ordinary turn.
LargePairCalls == <<Offer(<<1, 2>>, "oldest"), Take(<<1>>), Take(<<2>>)>>

Expected(n) ==
    CASE n = 8101 ->
            \* A ready Muse driver takes both wakes in one prompt.
            [owners |-> <<"external", "self">>,
             calls  |-> <<Take(<<1, 2>>)>>,
             writes |-> <<<<1, 2>>>>]
      [] n = 8102 ->
            \* While Muse waits for its model, only the external prefix parks.
            \* The next dispatch sees its turn still open. The self wake
            \* must wait without emitting until that turn has completed.
            [owners |-> <<"external", "self">>,
             calls  |-> <<Offer(<<1, 2>>, "owner"), Take(<<1>>), Wait(<<2>>), Take(<<2>>)>>,
             writes |-> <<<<1>>, <<2>>>>]
      [] n = 8103 ->
            \* Both replay claims precede the already queued person.
            [owners |-> <<"mail", "mail">>,
             calls  |-> LargePairCalls,
             writes |-> <<<<1>>, <<2>>, <<3>>>>]
      [] n = 8104 ->
            \* The person's turn is already open when the steers arrive.
            [owners |-> <<"mail", "mail">>,
             calls  |-> LargePairCalls,
             writes |-> <<<<1>>, <<2>>>>]
      [] n = 8105 ->
            \* The first ownership prefix itself exceeds the line limit.
            \* The remainder fits together once the driver can write it directly.
            [owners |-> <<"mail", "mail", "self">>,
             calls  |-> <<Offer(<<1, 2, 3>>, "owner"), Offer(<<1, 2>>, "oldest"),
                          Take(<<1>>), Take(<<2, 3>>)>>,
             writes |-> <<<<0>>, <<1>>, <<2, 3>>>>]
      [] n = 8106 ->
            \* A cut mixed prompt owes a continuation and only its peer body.
            [owners |-> <<"self", "mail">>,
             calls  |-> <<Take(<<2>>)>>,
             writes |-> <<<<0>>, <<2>>>>]
      [] n = 8107 ->
            \* Fresh mail has no replay priority.
            [owners |-> <<"mail", "mail">>,
             calls  |-> LargePairCalls,
             writes |-> <<<<1>>, <<2>>>>]
=============================================================================
