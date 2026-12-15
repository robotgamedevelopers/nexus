"""Game Layer S8 role playbooks for worker, reader, and held coordinator seats."""

_SHELL_UNSAFE = "\"'\\`$;&|<>"

def _safe_git_identity_part(s):
    if type(s) != "string" or not s:
        return False
    for ch in s.elems():
        if ch < " " or ch == "\u007f" or ch in _SHELL_UNSAFE:
            return False
    return True

def render_playbook(role, identity = None):
    if type(role) != "string":
        return "UNKNOWN ROLE PLAYBOOK: " + repr(role)
    ident_str = ""
    if type(identity) == "dict":
        name = identity.get("name")
        email = identity.get("email")
        if _safe_git_identity_part(name) and _safe_git_identity_part(email):
            ident_str = "git config user.name \"" + name + "\" && git config user.email \"" + email + "\""
    if role == "worker":
        lines = [
            "WORKER PLAYBOOK:",
            "1. nexus_sprint take <card>@<gen>",
            "2. Work strictly inside PATHS:; do not edit outside allowed files.",
            "3. Commit with sprint identity" + (": " + ident_str if ident_str else "."),
            "4. Run all DONE-WHEN checks cleanly at Head SHA and push branch.",
            "5. Report with Verdict: LAND | HOLD | FAIL and full 40-hex Head: <sha>.",
            "   If blocked by base bug or brief defect, finish --failed --reason \"refuted: ...\" or \"brief-defect: ...\" with THE ONE THING LEFT: and PATHS-PROPOSED:.",
        ]
        return "\n".join(lines)
    if role == "reader":
        lines = [
            "READER PLAYBOOK:",
            "1. nexus_sprint take <card>.r<k>.<n>@<gen>",
            "2. Inspect diff between base_sha and head_sha cold (you never review your own attempt).",
            "3. Verify Head matches branch origin, PATHS: scope holds, and DONE-WHEN checks ran at Head.",
            "4. Answer nexus_sprint read <id>@<gen> yes | fix --finding \"<path>:<line>: <defect>\".",
        ]
        return "\n".join(lines)
    if role == "coordinator":
        lines = [
            "COORDINATOR PLAYBOOK:",
            "1. Stay held (held=true) when coordinating so zero worker/reader cards are self-dealt.",
            "2. Reclaim stalled/offline cards with nexus_sprint release.",
            "3. Merge ready cards sub-second or handle judgements with nexus_sprint land / judge / replace.",
            "4. Never loop retry on land-rate judgements after stream active == 0.",
        ]
        return "\n".join(lines)
    return "UNKNOWN ROLE PLAYBOOK: " + role

def test_playbooks():
    w = render_playbook("worker", {"name": "Emma", "email": "emma@example.com"})
    r = render_playbook("reader")
    c = render_playbook("coordinator")
    assert_true("Verdict: LAND | HOLD | FAIL" in w and "PATHS-PROPOSED:" in w, "worker playbook fields")
    assert_true("git config user.name \"Emma\"" in w, "safe identity included")
    assert_true("never review your own" in r, "reader anti-self-review rule")
    assert_true("held=true" in c and "active == 0" in c, "coordinator held & post-done discipline")
    w_bad_type = render_playbook("worker", "not-a-dict")
    assert_true("git config" not in w_bad_type, "non-dict identity does not crash or emit command")
    w_inj = render_playbook("worker", {"name": "Emma\"; rm -rf / #", "email": "e@example.com"})
    assert_true("git config" not in w_inj, "shell metacharacters in identity refused")
    w_nl = render_playbook("worker", {"name": "Emma\necho pwn", "email": "e@example.com"})
    assert_true("git config" not in w_nl, "newline injection in identity refused")
    assert_true("UNKNOWN ROLE PLAYBOOK" in render_playbook(123), "non-string role handled")
