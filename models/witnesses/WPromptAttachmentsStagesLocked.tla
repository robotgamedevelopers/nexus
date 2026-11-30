------------------ MODULE WPromptAttachmentsStagesLocked ------------------
\* Reversed witness: the lock leaves loads alone and a load that ends while locked makes its attachment ready (a
\* clipboard image read that finished after the lock came up lands in the prompt). StagesOnlyUnlocked must reject it.
EXTENDS PromptAttachments

BrokenLoad(i, ok) ==
    /\ i \in inflight
    /\ inflight' = inflight \ {i}
    /\ list' = [k \in DOMAIN list |->
                  IF list[k].id = i /\ list[k].st = "loading"
                      THEN [list[k] EXCEPT !.st = IF ok THEN "ready" ELSE "failed"]
                      ELSE list[k]]
    /\ UNCHANGED <<next, locked, uploading, delivered, gone, sizes>>

BrokenLock ==
    /\ locked' = TRUE
    /\ UNCHANGED <<list, next, inflight, uploading, delivered, gone, sizes>>

BrokenNext ==
    \/ \E t \in Tabs, s \in Sizes : Paste(t, s)
    \/ PasteRefused
    \/ \E i \in inflight, ok \in BOOLEAN : BrokenLoad(i, ok)
    \/ \E i \in IdsOf(list) : Remove(i)
    \/ BrokenLock
    \/ Unlock
    \/ \E t \in Tabs : Send(t)
    \/ UploadOk
    \/ UploadFail

BrokenSpec == Init /\ [][BrokenNext]_vars
=============================================================================
