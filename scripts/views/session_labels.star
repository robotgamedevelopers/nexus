"""Stock wording for session menus, session name answers, and migration notices."""

__exports__ = ("session_unnamed", "login_seed_failed_notice", "import_fix_words")

def session_unnamed():
    return "new session"

def import_fix_words(code):
    if code == "roster_files_pair":
        return "both roster files must be there together, or neither"
    return code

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
