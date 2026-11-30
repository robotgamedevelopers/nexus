------------------ MODULE WPromptAttachmentsRestoresLast ------------------
\* Reversed witness: an upload that failed puts its attachments back at the end of the strip, after one a send carried
\* over that was pasted before them. InPasteOrder must reject it.
EXTENDS PromptAttachments

BrokenUploadFail ==
    /\ uploading # <<>>
    /\ list' = list \o uploading
    /\ uploading' = <<>>
    /\ UNCHANGED <<next, locked, inflight, delivered, gone, sizes>>

BrokenSpec == Init /\ [][NextWith(Paste, Load, Send, BrokenUploadFail)]_vars
=============================================================================
