"""nexus_mail's, nexus_discord's and nexus_bsky's accounts (roadmap row 1.11): decide_mail and, the same way,
decide_discord and decide_bsky. The calling AI's own Mox mailbox (Discord bot, Bluesky account), chosen from nexus-config/credentials.json as v1.0.80's credentials policy
chose it for op "mail" (policy/rules/server/credentials.star decide; for_mail in
credentials_services.star). The server reads the file (owner-only, at most 1 MiB) and passes it here parsed, as `file`
(None when there is none), with the AI its connection names. The answer names the mailbox, never a secret's value.

The file is checked as v1 checked it for this decision: its top-level fields, the service entries (discord, mail,
bsky), the default entry (which may hold no mailbox), and each AI's entry, its services and that no two AIs share a
mailbox, secret or address. v1 also checked the GitHub and ssh parts of each entry for every decision; those parts are
the GitHub and ssh rows' and are let through here unchecked."""

load(
    "policy/credentials_services.star",
    "check_ai_services",
    "fields",
    "for_bsky",
    "for_discord",
    "for_mail",
    "is_name",
    "is_str",
    "new_service_seen",
    "parse_services",
    "refused",
    "where",
)

_TOP = ["logins", "identities", "bsky", "discord", "mail", "default", "ais"]
_ENTRY = ["github", "ssh", "repos", "hosts", "bsky", "discord", "mail"]

def _parse(file):
    """(config, None), or (None, the error naming the place), as v1's parse for what a mail decision reads."""
    if file == None:
        file = {}
    err = fields(file, _TOP, "the file")
    if err:
        return None, err
    c = {}
    for key in _TOP:
        c[key] = file.get(key, {})
    for key in ["logins", "identities", "bsky", "discord", "mail", "ais"]:
        if type(c[key]) != "dict":
            return None, where(key) + " must be an object of names"
    err = parse_services(c)
    if err:
        return None, err
    d = c["default"]
    if type(d) != "dict":
        return None, where("default") + " must be an object"
    if "discord" in d:
        return None, (where("default.discord") +
                      " is not allowed; every AI must have its own Discord bot account in ais.<ai>.discord")
    if "mail" in d:
        return None, where("default.mail") + " is not allowed: each AI must have its own Mox mailbox in ais.<ai>.mail"
    if "bsky" in d:
        return None, where("default.bsky") + " is not allowed: each AI must have its own Bluesky account in ais.<ai>.bsky"
    seen = new_service_seen()
    for ai in c["ais"]:
        if not is_name(ai):
            return None, where("ais") + ": " + repr(ai) + " is not an AI's name"
        e = c["ais"][ai]
        path = "ais." + ai
        err = fields(e, _ENTRY, path)
        if err:
            return None, err
        for kind, words in [("discord", "a Discord bot's name (one bot per AI)"),
                            ("mail", "a Mox mailbox entry name (one per AI)"),
                            ("bsky", "a Bluesky entry name (one per AI)")]:
            if kind in e:
                n = e[kind]
                if not is_str(n):
                    return None, where(path + "." + kind) + " must be " + words
                if n not in c[kind]:
                    return None, where(path + "." + kind) + " names " + repr(n) + ", which " + kind + " does not define"
        err = check_ai_services(c, ai, seen)
        if err:
            return None, err
    return c, None

def decide_mail(file, ai):
    """The mailbox `ai` works: {outcome "ran", kind, name, account (the address), secret (its MOX_ name), from, host,
    imap_port, smtp_port, tls}, or {outcome, why} refused, in v1's words."""
    c, err = _parse(file)
    if err:
        return refused("refused-config", err)
    return for_mail(c, ai)

def decide_discord(file, ai):
    """The Discord bot `ai` works: {outcome "ran", kind, name, account (the bot), secret (its DISCORD_ name), from, and
    api when the entry names one}, or {outcome, why} refused, in v1's words."""
    c, err = _parse(file)
    if err:
        return refused("refused-config", err)
    return for_discord(c, ai)

def decide_bsky(file, ai):
    """The Bluesky account `ai` works: {outcome "ran", kind, name, account (the handle), secret (its BSKY_ name), from,
    pds}, or {outcome, why} refused, in v1's words."""
    c, err = _parse(file)
    if err:
        return refused("refused-config", err)
    return for_bsky(c, ai)

def test_bsky_credentials():
    file = {
        "bsky": {"emma-sky": {"handle": "emma.example.com", "secret": "BSKY_EMMA"}},
        "ais": {"emma": {"bsky": "emma-sky"}, "ivy": {}},
    }
    a = decide_bsky(file, "emma")
    if (a["outcome"] != "ran" or a["secret"] != "BSKY_EMMA" or a["account"] != "emma.example.com" or
        a["pds"] != "https://bsky.social" or a["from"] != "ai"):
        fail("emma's own account, on v1's default server: " + repr(a))
    n = decide_bsky(file, "ivy")
    if n["outcome"] == "ran" or "no Bluesky credential for ivy" not in n["why"] or "in ivy's vault seat" not in n["why"]:
        fail("an AI with no account is refused, and told where its own secret goes: " + repr(n))
    file["ais"]["ivy"] = {"bsky": "emma-sky"}
    if decide_bsky(file, "ivy")["outcome"] != "refused-config":
        fail("two AIs on one account are refused whole")

def test_discord_credentials():
    file = {
        "discord": {"emma-bot": {"bot": "emma", "secret": "DISCORD_EMMA"}},
        "ais": {"emma": {"discord": "emma-bot"}, "ivy": {}},
    }
    a = decide_discord(file, "emma")
    if a["outcome"] != "ran" or a["secret"] != "DISCORD_EMMA" or a["from"] != "ai" or "api" in a:
        fail("emma's own bot: " + repr(a))
    n = decide_discord(file, "ivy")
    if n["outcome"] == "ran" or "no Discord bot credential for ivy" not in n["why"] or "in ivy's vault seat" not in n["why"]:
        fail("an AI with no bot is refused: " + repr(n))
    d = decide_discord({"discord": file["discord"], "default": {"discord": "emma-bot"}}, "ivy")
    if d["outcome"] != "refused-config" or "default.discord is not allowed" not in d["why"]:
        fail("a default bot is refused: " + repr(d))
    file["ais"]["ivy"] = {"discord": "emma-bot"}
    s = decide_discord(file, "ivy")
    if s["outcome"] != "refused-config":
        fail("two AIs on one bot are refused whole: " + repr(s))

def test_mail_credentials():
    good = {
        "mail": {"emma-box": {"address": "emma@mail.example", "secret": "MOX_EMMA", "host": "mail.example"},
                 "ada-box": {"address": "ada@mail.example", "secret": "MOX_ADA", "host": "127.0.0.1",
                             "imap_port": 1143, "smtp_port": 1025, "tls": False}},
        "ais": {"emma": {"mail": "emma-box", "github": "emma-login"}, "ada": {"mail": "ada-box"}, "ivy": {}},
    }
    a = decide_mail(good, "emma")
    if (a["outcome"] != "ran" or a["account"] != "emma@mail.example" or a["secret"] != "MOX_EMMA" or
        a["host"] != "mail.example" or a["imap_port"] != "993" or a["smtp_port"] != "587" or a["tls"] != "true" or
        a["from"] != "ai"):
        fail("emma's own mailbox, with v1's default ports and tls: " + repr(a))
    b = decide_mail(good, "ada")
    if b["imap_port"] != "1143" or b["smtp_port"] != "1025" or b["tls"] != "false":
        fail("ada's ports and tls=false: " + repr(b))
    n = decide_mail(good, "ivy")
    if n["outcome"] != "refused-credential" or (not n["why"].startswith("CREDENTIALS REFUSED: no Mox mailbox for ivy; ") or
                                             "in ivy's vault seat" not in n["why"] or "nexus-server" in n["why"]):
        fail("an AI with no mailbox is refused: " + repr(n))
    if decide_mail(None, "emma")["outcome"] != "refused-credential":
        fail("no file: no mailbox")
    shared = {"mail": good["mail"], "ais": {"emma": {"mail": "emma-box"}, "eve": {"mail": "emma-box"}}}
    s = decide_mail(shared, "emma")
    if s["outcome"] != "refused-config" or "shares Mox mailbox" not in s["why"]:
        fail("two AIs on one mailbox are refused whole: " + repr(s))
    d = decide_mail({"mail": good["mail"], "default": {"mail": "emma-box"}}, "emma")
    if d["outcome"] != "refused-config" or "default.mail is not allowed" not in d["why"]:
        fail("a default mailbox is refused: " + repr(d))
    w = decide_mail({"default": "x"}, "emma")
    if w["outcome"] != "refused-config" or "default must be an object" not in w["why"]:
        fail("a default that is no object is refused: " + repr(w))
    remote_plain = {"mail": {"x": {"address": "x@mail.example", "secret": "MOX_X", "host": "mail.example", "tls": False}},
                    "ais": {"x": {"mail": "x"}}}
    r = decide_mail(remote_plain, "x")
    if r["outcome"] != "refused-config" or "may be false only for 127.0.0.1" not in r["why"]:
        fail("tls=false toward another host is refused: " + repr(r))
    u = decide_mail({"mail": {}, "ais": {"emma": {"mail": "nope"}}}, "emma")
    if u["outcome"] != "refused-config" or "which mail does not define" not in u["why"]:
        fail("an undefined mailbox is refused: " + repr(u))
