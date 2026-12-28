"""Stock wording for session menus, session name answers, and migration notices."""

load("scripts/views/theme.star", "resolve_theme")

__exports__ = ("session_unnamed",)

def session_unnamed():
    return "new session"

def opening_prompt(layer = {}):
    """What Command-N's new session is sent first, for the AI alone; "" sends nothing. The layer's
    ui_text.session_new_prompt."""
    resolved = resolve_theme(layer)
    return (resolved if resolved["ok"] else resolve_theme())["theme"]["ui_text"]["session_new_prompt"]

def new_session_failed(why):
    return "Could not make a session: " + why

def new_page_given_back(end):
    """What was entered on a new session's page, held where the person is now: the page was left, closed or refused before
    its session was made."""
    how = {"left": "Left the new session before it was made", "closed": "Closed the new session before it was made"}
    return how.get(end, "The new session was not made") + ": what you entered is held, unsent."

def test_opening_prompt():
    if opening_prompt() != "Let's begin" or opening_prompt({"theme_mode": "none"}) != "Let's begin":
        fail("the stock opening")
    for text in ["Good morning", ""]:
        if opening_prompt({"ui_text": {"session_new_prompt": text}}) != text:
            fail("the layer's opening")

def import_fix_words(code):
    if code == "roster_files_pair":
        return "both roster files must be there together, or neither"
    return code

def import_cut_words(n):
    """What stands first in a tab whose oldest entries the import of v1 left behind (app/migration/importer_sessions.cpp)."""
    return ("The first " + n + " entries of this conversation were left in nexus v1's store: it is longer than one " +
            "conversation can be here.")

def login_seed_failed_notice(failed):
    if not failed:
        return ""
    if len(failed) == 1:
        it = failed[0]
        return ("nexus could not copy the saved " + it.get("provider", "vendor") +
                " sign-in for account " + it.get("account", "") +
                " into " + it.get("ai", "") + "'s home; sign " +
                it.get("ai", "") + " in again.")
    parts = []
    for it in failed:
        parts.append(it.get("ai", "") + " (" + it.get("provider", "vendor") + " " + it.get("account", "") + ")")
    return "nexus could not copy saved sign-ins into per-AI homes (" + ", ".join(parts) + "); sign each in again."

def test_migration_notices():
    if import_fix_words("roster_files_pair") != "both roster files must be there together, or neither":
        fail("unexpected roster_files_pair words")
    if import_fix_words("custom") != "custom":
        fail("unexpected fallback fix words")
    if not import_cut_words("12").startswith("The first 12 entries of this conversation"):
        fail("unexpected words for a conversation that was cut")
    if login_seed_failed_notice([]) != "":
        fail("empty failed list should produce empty notice")
    one = login_seed_failed_notice([{"account": "codex-shared", "provider": "codex", "ai": "aurora"}])
    if one != "nexus could not copy the saved codex sign-in for account codex-shared into aurora's home; sign aurora in again.":
        fail("unexpected single failed seed notice: " + one)
    two = login_seed_failed_notice([
        {"account": "codex-shared", "provider": "codex", "ai": "aurora"},
        {"account": "grok-main", "provider": "grok", "ai": "stella"},
    ])
    if "aurora (codex codex-shared)" not in two or "stella (grok grok-main)" not in two:
        fail("unexpected multi failed seed notice: " + two)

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

def session_name_answer(name):
    """The answer to /name alone, in the conversation: the name as it is, nothing in it read as Markdown."""
    text = name or session_unnamed()
    for ch in ["\\", "`", "*", "_", "[", "]", "<", ">"]:
        text = text.replace(ch, "\\" + ch)
    return "**Name**\n" + text

def test_session_name_answer():
    if session_name_answer("Store survey") != "**Name**\nStore survey":
        fail("the name")
    if session_name_answer("a_b*") != "**Name**\na\\_b\\*":
        fail("its characters stay as they are: " + session_name_answer("a_b*"))
    if session_name_answer("") != "**Name**\n" + session_unnamed():
        fail("one without a name")
