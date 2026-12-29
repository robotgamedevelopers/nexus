"""Words for what the server tells the person about an account's login it renews itself (row 2.5).

The engine calls renewal_notice (app/engine/claude_renewals_engine.cpp) once when an account's Claude login cannot be
renewed and nexus cannot get past that alone. It gets the account's name and what stands in the way, never a reason
with a value in it, and puts the answer into the account's sessions.
"""

_WHY = {
    "no-settings": "the installed Claude Code does not say how to renew a login. Update or reinstall Claude Code",
    "deferred": "the login service has not answered yet. nexus keeps trying, and what waits goes when it has",
    "unusable": "the stored login cannot be read. Sign in to the account again",
    "other-email": "the stored login is of another email than the account's. Sign in with the account's own",
}

def renewal_notice(account, what):
    why = _WHY.get(what, "")
    if not why:
        return ""
    return "nexus cannot renew " + account + "'s login: " + why + "."

def test_renewal_notice():
    said = renewal_notice("work", "no-settings")
    if said != ("nexus cannot renew work's login: the installed Claude Code does not say how to renew a login. " +
                "Update or reinstall Claude Code."):
        fail("no settings: " + said)
    said = renewal_notice("work", "unusable")
    if said != "nexus cannot renew work's login: the stored login cannot be read. Sign in to the account again.":
        fail("unusable: " + said)
    said = renewal_notice("work", "other-email")
    if said != ("nexus cannot renew work's login: the stored login is of another email than the account's. " +
                "Sign in with the account's own."):
        fail("other email: " + said)
    said = renewal_notice("work", "deferred")
    if said != ("nexus cannot renew work's login: the login service has not answered yet. nexus keeps trying, and what " +
                "waits goes when it has."):
        fail("deferred: " + said)
    if renewal_notice("work", "renewed") != "":
        fail("a renewal that was made says nothing")
