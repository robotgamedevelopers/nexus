"""Stock wording for session menus and session name answers."""

__exports__ = ("session_unnamed",)

def session_unnamed():
    return "new session"

# A session's delivery error, worded from the facts the window holds (session_status: error_code and
# uncertain_dispatch; sync_facts). The engine sends the code, never the sentence.
_STATUS_TEXT = {
    "dispatch_uncertain": "Prompt delivery could not be confirmed. Check the transcript before retrying.",
    "dispatch_failed": "The driver could not accept this prompt.",
}
_STATUS_PRIOR_UNCERTAIN = "A prior prompt delivery could not be confirmed. Check the transcript before retrying."
_STATUS_ALSO_UNCERTAIN = " A prior delivery is still unconfirmed."

def session_status_text(error_code, uncertain_dispatch = False, after_success = False):
    """The words for a session status's error_code; empty for none or a code with no words here."""
    if error_code == "dispatch_uncertain" and after_success:
        return _STATUS_PRIOR_UNCERTAIN
    text = _STATUS_TEXT.get(error_code, "")
    if error_code == "dispatch_failed" and uncertain_dispatch:
        text += _STATUS_ALSO_UNCERTAIN
    return text

def test_session_status_text():
    if session_status_text("dispatch_failed") != "The driver could not accept this prompt.":
        fail("dispatch_failed wording")
    if not session_status_text("dispatch_failed", True).endswith("still unconfirmed."):
        fail("dispatch_failed with a prior unconfirmed delivery")
    if not session_status_text("dispatch_uncertain").startswith("Prompt delivery"):
        fail("dispatch_uncertain wording")
    if not session_status_text("dispatch_uncertain", True, True).startswith("A prior prompt delivery"):
        fail("dispatch_uncertain after a later success")
    if session_status_text("") != "" or session_status_text("unknown_code") != "":
        fail("no words for no code")
