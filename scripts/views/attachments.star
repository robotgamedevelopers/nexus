"""Words for a prompt's attachments: a quoted image the window sends the server with the prompt.

The server places an attachment in the session's working directory, under incoming/, or refuses it with a code
(app/engine/attachment_receive.h), sometimes with the system's words after a space: "unwritable No space left on
device". The window says it in these words, as v1.0.80 did (src/frame_host.cpp: "Attachment upload failed for
<name>. <why>", the why being what tools/nexus-receive said).
"""

_WHY = {
    "bad-name": lambda detail: "invalid attachment filename",
    "too-large": lambda detail: "attachment exceeds the 32 MiB limit",
    "no-workspace": lambda detail: "the selected AI instance has no working directory on this server" + _system(detail),
    "workspace-not-absolute": lambda detail: "the configured working directory must be absolute",
    "unwritable": lambda detail: "the file could not be written on the server" + _system(detail),
    "unknown-session": lambda detail: "this window cannot send files to that conversation",
    "malformed-upload": lambda detail: "the window sent it wrongly; send it again",
    "server-too-old": lambda detail: "the server is too old to take attachments; update it",
    "link-lost": lambda detail: "the link to the server ended before it was placed; check the conversation, then send again",
    "unsupported": lambda detail: "this server takes no attachments",
    "unsupported-here": lambda detail: "this server cannot place files on its disk",
}

def _system(detail):
    if detail == "":
        return ""
    return " (" + detail + ")"

def attachment_upload_failed_text(name, reason):
    """The words for an attachment the server did not place: name is the file's, reason the server's code."""
    code = reason
    detail = ""
    space = reason.find(" ")
    if space >= 0:
        code = reason[:space]
        detail = reason[space + 1:]
    why = _WHY.get(code)
    said = "Check the server connection." if why == None else why(detail)
    if not said.endswith("."):
        said = said + "."
    return "Attachment upload failed for " + name + ". " + said[0].upper() + said[1:]

def attachment_uploading_text():
    """A prompt sent while an earlier message's attachment is still uploading, in any conversation."""
    return "An attachment is uploading. Send this bubble when it finishes."

def paste_too_long_text():
    """A paste larger than one attachment may be."""
    return "The paste exceeds the 32 MiB attachment limit."

def attachment_paths_too_long_text():
    """The prompt, its attachments' paths in, is past the prompt limit."""
    return "Attachment paths exceed the prompt limit."

def attachment_not_loaded_text(name):
    """A quoted image whose bytes the window does not hold yet."""
    return name + " has not loaded yet: wait for it to show, then send again."

def attachment_prompt_failed_text(why):
    """The prompt, its attachments placed, could not be sent."""
    return "Could not send prompt: " + why

def test_attachment_upload_failed_text():
    if attachment_upload_failed_text("shot.png", "bad-name") != "Attachment upload failed for shot.png. Invalid attachment filename.":
        fail("bad-name wording")
    if attachment_upload_failed_text("a.txt", "unwritable No space left on device") != "Attachment upload failed for a.txt. The file could not be written on the server (No space left on device).":
        fail("unwritable wording carries the system's words")
    if attachment_upload_failed_text("a.txt", "a-code-not-known") != "Attachment upload failed for a.txt. Check the server connection.":
        fail("an unknown code still says something")
    for code in _WHY:
        if not attachment_upload_failed_text("f", code).startswith("Attachment upload failed for f. "):
            fail("no words for " + code)
