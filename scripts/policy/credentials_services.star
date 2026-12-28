"""Per-AI service credentials (discord, mail, bsky): v1.0.80's policy/rules/server/credentials_services.star, with
its words. Changed: this docstring, and a refusal names where v2 keeps the secret, the AI's own vault seat (v1 kept them
all in the nova-secrets seat nexus-server). v2's nexus_mail, nexus_discord and nexus_bsky read it through
mail_credentials.star (roadmap row 1.11)."""

FILE = "credentials.json"
REFUSED = "CREDENTIALS REFUSED"

UPPER = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
LOWER = "abcdefghijklmnopqrstuvwxyz"
DIGITS = "0123456789"
ALNUM = UPPER + LOWER + DIGITS
_DEFAULT_BSKY_PDS = "https://bsky.social"

def is_str(s):
    return type(s) == "string"

def only(s, chars):
    return s.lstrip(chars) == ""

def is_name(s):
    # A login's, an identity's or an AI's name: [A-Za-z0-9][A-Za-z0-9._-]{0,63}
    return is_str(s) and len(s) >= 1 and len(s) <= 64 and s[0] in ALNUM and only(s, ALNUM + "._-")

def is_secret(s):
    # A nova-secrets key's name: [A-Za-z_][A-Za-z0-9_]{0,127}
    return is_str(s) and len(s) >= 1 and len(s) <= 128 and s[0] in UPPER + LOWER + "_" and only(s, ALNUM + "_")

def is_host(s):
    # A host as a call names it: [A-Za-z0-9][A-Za-z0-9.-]{0,252}; never an option ("-oProxyCommand=...").
    return is_str(s) and len(s) >= 1 and len(s) <= 253 and s[0] in ALNUM and only(s, ALNUM + ".-")

def _is_discord_api(s):
    # Base API URL for Discord REST v10 (default https://discord.com/api/v10; loopback HTTP for offline tests).
    return (is_str(s) and len(s) >= 1 and len(s) <= 256 and
            (s.startswith("https://") or s.startswith("http://127.0.0.1:")) and
            not s.endswith("/") and ".." not in s and
            only(s, ALNUM + ".:/-_~"))

def _is_email(s):
    # A mailbox address (<local>@<domain>): single @, safe printable characters, no CR/LF/angle/comma/quotes.
    if not is_str(s) or len(s) < 3 or len(s) > 254:
        return False
    parts = s.split("@")
    if len(parts) != 2:
        return False
    local, dom = parts[0], parts[1]
    if not local or len(local) > 64 or not only(local, ALNUM + "._+-"):
        return False
    if local[0] == "." or local[-1] == "." or ".." in local:
        return False
    return is_host(dom) and "." in dom and dom[0] != "." and dom[-1] != "." and ".." not in dom

def _is_port(v):
    return type(v) == "int" and v >= 1 and v <= 65535

def _is_bsky_handle(s):
    # A Bluesky handle (domain labels) or DID (did:<method>:<id>).
    if not is_str(s) or len(s) < 3 or len(s) > 253:
        return False
    if s.startswith("did:"):
        parts = s.split(":")
        if len(parts) < 3 or not parts[1] or not only(parts[1], LOWER + DIGITS):
            return False
        rest = s[4 + len(parts[1]) + 1:]
        return len(rest) >= 1 and only(rest, ALNUM + "._-:%")
    if "." not in s or not only(s, ALNUM + ".-"):
        return False
    labels = s.split(".")
    for lbl in labels:
        if len(lbl) < 1 or len(lbl) > 63 or lbl[0] not in ALNUM or lbl[-1] not in ALNUM:
            return False
    return not only(labels[-1], DIGITS)

def _is_bsky_pds(s):
    # HTTPS PDS URL (https://host[:port]) or loopback HTTP (http://127.0.0.1:<port>) for offline tests.
    if not is_str(s) or len(s) < 9 or len(s) > 256 or not only(s, ALNUM + ".:/-"):
        return False
    if s.startswith("https://"):
        rest = s[8:]
        if not rest or "/" in rest:
            return False
        parts = rest.split(":")
        if len(parts) > 2 or not parts[0] or parts[0][0] not in ALNUM or parts[0][-1] not in ALNUM:
            return False
        if not only(parts[0], ALNUM + ".-"):
            return False
        if len(parts) == 2:
            p = parts[1]
            return len(p) >= 1 and len(p) <= 5 and only(p, DIGITS) and p[0] != "0" and int(p) <= 65535
        return True
    if s.startswith("http://127.0.0.1:"):
        p = s[17:]
        return len(p) >= 1 and len(p) <= 5 and only(p, DIGITS) and p[0] != "0" and int(p) <= 65535
    return False

def where(path):
    return FILE + ": " + path

def fields(obj, allowed, path):
    """An error for an object that is not one, holds an unknown field or a null; else None."""
    if type(obj) != "dict":
        return where(path) + " must be an object"
    for key in obj:
        if key not in allowed:
            return where(path) + ": unknown field " + repr(key) + " (it may hold " + ", ".join(allowed) + ")"
        if obj[key] == None:
            return where(path + "." + key) + " is null; leave the field out instead"
    return None

def ran(kind, name, account, secret, level):
    return {"outcome": "ran", "kind": kind, "name": name, "account": account, "secret": secret, "from": level}

def refused(kind, why):
    return {"outcome": kind, "why": REFUSED + ": " + why}

def no_grant(why):
    return refused("refused-grant", why)

def way_out(how, what):
    """The end of every capability refusal: who grants it, how, and how to ask. The words are defined once, in
    tests/policy/refusal_cases.json, and said the same by tools/capabilities (WayOut) and src/accounts/way_out.h."""
    return ("the person, or the AI marked admin in ais.json, grants it by " + how + "; ask for it with nexus_bus_send " +
            "to the admin AI, or ask the person in your tab, naming " + what + " and what you need it for")

def no_credential(why):
    return refused("refused-credential", why)

def own(c, ai):
    return c["ais"].get(ai, {})

def parse_services(c):
    seen_discord_secrets = {}
    for n in c["discord"]:
        d = c["discord"][n]
        if (not is_name(n) or fields(d, ["bot", "secret", "api"], "discord." + n) != None or
            not is_name(d.get("bot")) or not is_secret(d.get("secret"))):
            return (where("discord.") + n + " needs a name, \"bot\" (the bot name or id) and \"secret\" " +
                    "(a nova-secrets key name starting with DISCORD_)")
        sec = d["secret"]
        if not sec.startswith("DISCORD_"):
            return where("discord." + n + ".secret") + " must be a nova-secrets key name starting with DISCORD_"
        if "api" in d and not _is_discord_api(d["api"]):
            return where("discord." + n + ".api") + " must be an https:// URL (without a trailing slash)"
        if sec in seen_discord_secrets:
            return (where("discord." + n + ".secret") + " shares nova-secrets key " + repr(sec) +
                    " with discord." + seen_discord_secrets[sec] + " (every AI must have its own Discord bot token)")
        seen_discord_secrets[sec] = n
    seen_mail_secrets = {}
    seen_mail_addrs = {}
    for n in c["mail"]:
        m = c["mail"][n]
        if not is_name(n):
            return where("mail.") + n + " needs a valid entry name"
        err = fields(m, ["address", "secret", "host", "imap_port", "smtp_port", "tls"], "mail." + n)
        if err:
            return err
        addr = m.get("address")
        if not _is_email(addr):
            return where("mail." + n + ".address") + " must be an email address"
        sec = m.get("secret")
        if not is_secret(sec) or not sec.startswith("MOX_"):
            return where("mail." + n + ".secret") + " must be a nova-secrets key name starting with MOX_"
        host = m.get("host")
        if not is_host(host):
            return where("mail." + n + ".host") + " must be a mail server host name"
        if "imap_port" in m and not _is_port(m["imap_port"]):
            return where("mail." + n + ".imap_port") + " must be a TCP port from 1 to 65535"
        if "smtp_port" in m and not _is_port(m["smtp_port"]):
            return where("mail." + n + ".smtp_port") + " must be a TCP port from 1 to 65535"
        if "tls" in m:
            if type(m["tls"]) != "bool":
                return where("mail." + n + ".tls") + " must be true or false"
            if not m["tls"] and host != "127.0.0.1":
                return where("mail." + n + ".tls") + " may be false only for 127.0.0.1 (tests)"
        norm_addr = addr.lower()
        if norm_addr in seen_mail_addrs:
            return (where("mail." + n + ".address") + " shares address " + addr + " with mail." +
                    seen_mail_addrs[norm_addr] + "; each AI must have its own Mox mailbox")
        if sec in seen_mail_secrets:
            return (where("mail." + n + ".secret") + " shares secret " + sec + " with mail." +
                    seen_mail_secrets[sec] + "; each AI must have its own Mox secret")
        seen_mail_addrs[norm_addr] = n
        seen_mail_secrets[sec] = n
    seen_bsky_secrets = {}
    for n in c["bsky"]:
        b = c["bsky"][n]
        if not is_name(n):
            return where("bsky.") + n + " needs a valid entry name"
        err = fields(b, ["handle", "secret", "pds"], "bsky." + n)
        if err:
            return err
        if not _is_bsky_handle(b.get("handle")):
            return where("bsky." + n + ".handle") + " must be a Bluesky handle or DID"
        sec = b.get("secret")
        if not is_secret(sec) or not sec.startswith("BSKY_"):
            return where("bsky." + n + ".secret") + " must be a nova-secrets key name starting with BSKY_"
        if "pds" in b and not _is_bsky_pds(b["pds"]):
            return where("bsky." + n + ".pds") + " must be an https:// PDS URL or http://127.0.0.1:<port>"
        if sec in seen_bsky_secrets:
            return (where("bsky." + n + ".secret") + " shares secret " + sec + " with bsky." +
                    seen_bsky_secrets[sec] + "; each AI must have its own Bluesky secret")
        seen_bsky_secrets[sec] = n
    return None

def new_service_seen():
    return {
        "discord": {},
        "mail_entries": {}, "mail_secrets": {}, "mail_addrs": {},
        "bsky_entries": {}, "bsky_secrets": {},
    }

def check_ai_services(c, ai, seen):
    entry = c["ais"][ai]
    if "discord" in entry:
        dn = entry["discord"]
        if dn in seen["discord"]:
            return (where("ais." + ai + ".discord") + " shares Discord bot " + repr(dn) + " with ais." +
                    seen["discord"][dn] + ".discord (every AI must have its own Discord bot account)")
        seen["discord"][dn] = ai
    mn = entry.get("mail", "")
    if mn:
        if mn in seen["mail_entries"]:
            return (where("ais." + ai + ".mail") + " shares Mox mailbox " + repr(mn) + " with " +
                    seen["mail_entries"][mn] + "; each AI must have its own Mox mailbox")
        sec = c["mail"][mn]["secret"]
        addr = c["mail"][mn]["address"].lower()
        if sec in seen["mail_secrets"]:
            return (where("ais." + ai + ".mail") + " shares secret " + sec + " with " +
                    seen["mail_secrets"][sec] + "; each AI must have its own Mox secret")
        if addr in seen["mail_addrs"]:
            return (where("ais." + ai + ".mail") + " shares address " + c["mail"][mn]["address"] +
                    " with " + seen["mail_addrs"][addr] + "; each AI must have its own Mox mailbox")
        seen["mail_entries"][mn] = ai
        seen["mail_secrets"][sec] = ai
        seen["mail_addrs"][addr] = ai
    bn = entry.get("bsky", "")
    if bn:
        if bn in seen["bsky_entries"]:
            return (where("ais." + ai + ".bsky") + " shares Bluesky entry " + repr(bn) + " with " +
                    seen["bsky_entries"][bn] + "; each AI must have its own Bluesky credential")
        sec = c["bsky"][bn]["secret"]
        if sec in seen["bsky_secrets"]:
            return (where("ais." + ai + ".bsky") + " shares secret " + sec + " with " +
                    seen["bsky_secrets"][sec] + "; each AI must have its own Bluesky secret")
        seen["bsky_entries"][bn] = ai
        seen["bsky_secrets"][sec] = ai
    return None

def service_choice_text(ch):
    if ch["kind"] == "discord":
        return "discord=" + ch["name"] + " bot=" + ch["account"] + " key=" + ch["secret"] + " from=" + ch["from"]
    if ch["kind"] == "mail":
        return ("mail=" + ch["name"] + " address=" + ch["account"] + " key=" + ch["secret"] +
                " host=" + ch["host"] + " from=" + ch["from"])
    return ("bsky=" + ch["name"] + " handle=" + ch["account"] + " key=" + ch["secret"] +
            " pds=" + ch.get("pds", _DEFAULT_BSKY_PDS) + " from=" + ch["from"])

def for_discord(c, ai):
    """The Discord bot ai's nexus_discord runs on: strictly its own entry in ais.<ai>.discord, never default."""
    n = own(c, ai).get("discord", "")
    if n:
        d = c["discord"][n]
        ans = ran("discord", n, d["bot"], d["secret"], "ai")
        if "api" in d:
            ans["api"] = d["api"]
        return ans
    return no_credential("no Discord bot credential for " + ai + ": add a \"discord\" entry (secret starting " +
                         "with DISCORD_) and set ais." + ai + ".discord in nexus-config/" + FILE +
                         ", with the token in " + ai + "'s vault seat")

def for_mail(c, ai):
    """The AI's own Mox mailbox from ais.<ai>.mail: never from default, never from another AI."""
    if not is_name(ai):
        return no_credential("no Mox mailbox for an unnamed AI")
    n = own(c, ai).get("mail", "")
    if n:
        m = c["mail"][n]
        ans = ran("mail", n, m["address"], m["secret"], "ai")
        ans["host"] = m["host"]
        ans["imap_port"] = str(m.get("imap_port", 993))
        ans["smtp_port"] = str(m.get("smtp_port", 587))
        ans["tls"] = "true" if m.get("tls", True) else "false"
        return ans
    return no_credential(
        "no Mox mailbox for " + ai + "; " +
        way_out("adding \"mail\" and ais." + ai + ".mail in nexus-config/" + FILE +
                " and setting its MOX_ password in " + ai + "'s vault seat",
                "a Mox mailbox for " + ai))

def for_bsky(c, ai):
    """The AI's own Bluesky credential from ais.<ai>.bsky: never from default, never from another AI."""
    if not is_name(ai):
        return no_credential("no Bluesky credential for an unnamed AI")
    n = own(c, ai).get("bsky", "")
    if n:
        b = c["bsky"][n]
        ans = ran("bsky", n, b["handle"], b["secret"], "ai")
        ans["pds"] = b.get("pds", _DEFAULT_BSKY_PDS)
        return ans
    return no_credential(
        "no Bluesky credential for " + ai + "; " +
        way_out("adding \"bsky\" and ais." + ai + ".bsky in nexus-config/" + FILE +
                " and setting its BSKY_ app password in " + ai + "'s vault seat",
                "a Bluesky credential for " + ai))
