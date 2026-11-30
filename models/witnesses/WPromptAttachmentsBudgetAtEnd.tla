------------------ MODULE WPromptAttachmentsBudgetAtEnd ------------------
\* Reversed witness: every paste starts its load, and the budget is checked only when a load ends (as the window did
\* before 2026-11-30), so a batch of pastes holds every one of their loads at once. WithinBudget must reject it.
EXTENDS PromptAttachments

BrokenPaste(t, s) ==
    /\ ~locked
    /\ next <= MaxPaste
    /\ sizes' = Append(sizes, s)
    /\ list' = Append(list, [id |-> next, tab |-> t, st |-> "loading"])
    /\ inflight' = inflight \cup {next}
    /\ next' = next + 1
    /\ UNCHANGED <<locked, uploading, delivered, gone>>

BrokenSpec == Init /\ [][NextWith(BrokenPaste, Load, Send, UploadFail)]_vars
=============================================================================
