------------------- MODULE WPromptAttachmentsDropsAtSend -------------------
\* Reversed witness: a send takes the ready attachments and clears the tab's strip, so a loading one is neither sent
\* nor carried into the next message. Conserved must reject it.
EXTENDS PromptAttachments

BrokenSend(t) ==
    /\ uploading = <<>>
    /\ uploading' = Where(list, LAMBDA e : Taken(e, t))
    /\ list' = Where(list, LAMBDA e : e.tab # t)
    /\ UNCHANGED <<next, locked, inflight, delivered, gone, sizes>>

BrokenSpec == Init /\ [][NextWith(Paste, Load, BrokenSend, UploadFail)]_vars
=============================================================================
