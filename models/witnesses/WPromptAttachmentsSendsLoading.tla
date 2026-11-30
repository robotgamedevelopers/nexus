------------------ MODULE WPromptAttachmentsSendsLoading ------------------
\* Reversed witness: a send takes every attachment of its tab, a loading one (a placeholder with no file yet)
\* included. OnlyReadySent must reject it.
EXTENDS PromptAttachments

BrokenSend(t) ==
    /\ uploading = <<>>
    /\ uploading' = Where(list, LAMBDA e : e.tab = t)
    /\ list' = Where(list, LAMBDA e : e.tab # t)
    /\ UNCHANGED <<next, locked, inflight, delivered, gone, sizes>>

BrokenSpec == Init /\ [][NextWith(Paste, Load, BrokenSend, UploadFail)]_vars
=============================================================================
