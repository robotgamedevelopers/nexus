#!/usr/bin/env python3
"""Builds the ws-tools v1-parity fixture (cases.json, schemas.json, expected/*) from v1's source at v1.0.80 (`6f6b54693`).

    python3 -I build_fixture.py <nexus checkout> [<commit, default 6f6b54693>]

Nothing is compiled and nothing live is called: the toolkit's answers are v1's embedded assets
(tools/toolkit/assets at the commit, read with `git show`) put through the same formatting as tools/toolkit/{main,help,
answer}.go; every other expected text is v1's wording, copied from the source line the case cites. The output is
committed; this script is how it was made, so a reviewer can check a case against the code it names.
"""

import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = sys.argv[1] if len(sys.argv) > 1 else None
COMMIT = sys.argv[2] if len(sys.argv) > 2 else "6f6b54693"
if not REPO:
    sys.exit("usage: build_fixture.py <nexus checkout> [<commit>]")


def show(path):
    return subprocess.run(["git", "-C", REPO, "show", f"{COMMIT}:{path}"], check=True, capture_output=True).stdout


ASSETS = "tools/toolkit/assets/"
PORTS = json.loads(show(ASSETS + "ports.json"))
BOOKS = json.loads(show(ASSETS + "help.json"))
TOOLS_JSON = json.loads(show("drivers/rpc/nexus_rpc/tools.json"))

# ---------------------------------------------------------------- nexus_tools (tools/toolkit)

ANSWER_CAP = 16 * 1024  # answer.go answerCap


def head(text: bytes, what: str, full: bool) -> bytes:  # answer.go head
    if full or len(text) <= ANSWER_CAP:
        return text
    cut = text[:ANSWER_CAP].rfind(b"\n") + 1
    if cut == 0:
        cut = ANSWER_CAP
    note = f'\n[{what} is {len(text)} bytes; this is the first {cut}. Ask again with "full": true for all of it.]\n'
    return text[:cut] + note.encode()


def families():  # help.go families
    out = []
    for r in PORTS:
        if r["tool"] not in out:
            out.append(r["tool"])
    return sorted(out)


def how(r):  # help.go how
    if r["status"] == "pending" or not r.get("nexus"):
        return f"not a tool ({r['scope']})"
    depth = 0
    nexus = r["nexus"]
    for i, c in enumerate(nexus):
        if c == "(":
            depth += 1
        elif c == ")" and depth > 0:
            depth -= 1
        elif c == ";" and depth == 0:
            return nexus[:i].strip()
    return nexus.strip()


LIVE_MANUAL = {  # help.go liveManual
    "sprint": 'nova-sprint\'s own manual: nexus_sprint {"action":"help"}; one verb\'s table: nexus_sprint {"action":"help","args":["<verb>"]}; a role\'s playbook: nexus_sprint {"action":"help","args":["playbook","worker"]}. nova-sprint v2 has no card render, lint or verify (those were nova-swarm\'s): add lints every brief, and nexus_sprint {"action":"add","args":["--stream","<s>","--brief-file","<f>","--dry-run"]} checks one without adding it.',
}

INTRO = """nexus tools: every nova-tools and nova-sprint verb, by family, and the nexus_* MCP tool that runs it.
Call the tool named with "action" set to the verb and the rest of the command line in "args" where the tool takes them
(nexus_fleet {"action":"rented"}, nexus_sprint {"action":"take","args":["c1@2"]}, nexus_registry {"args":["machine","list"]}).
A family's manual: nexus_tools {"action":"help","tool":"<family>"}; one verb's: add "name":"<verb>".
Every row, with its scope and evidence: nexus_tools {"action":"catalog"} (narrow it with tool and name).
"""

OPERATIONS = ('nexus_tools answers catalog [tool] [name] [full]; help [tool] [name]; plays with tool fleet; '
              'show with tool fleet and name (a play or file); schema with tool config; plan or check with tool fleet and name; '
              'check or probe with tool sandbox')


def goq(s):  # Go %q for the ASCII values used here
    return json.dumps(s)


def family(tool):  # help.go family
    out = f"{tool} (nova-{tool})\n"
    for r in PORTS:
        if r["tool"] == tool:
            out += f"  {r['verb']}: {how(r)}\n"
    if tool in LIVE_MANUAL:
        out += f"  {LIVE_MANUAL[tool]}\n"
    return out


class Refused(Exception):
    pass


def help_(tool, name):  # help.go help
    names = families()
    if not tool and not name:
        out = INTRO + f"Families: {', '.join(names)}.\n"
        for f in names:
            out += "\n" + family(f)
        return out
    if not tool:
        out = "".join(f"{r['tool']} {r['verb']}: {how(r)}\n" for r in PORTS if r["verb"] == name)
        if not out:
            raise Refused(f"unknown help topic {goq(name)}: no family has that verb; give tool (one of {', '.join(names)}), "
                          "or leave both out for the whole catalog")
        return out
    if tool not in names:
        raise Refused(f"unknown help topic tool={goq(tool)}: the families are {', '.join(names)}; leave tool out for the whole catalog")
    if not name:
        manual = BOOKS.get(tool, {}).get("", "")
        if manual and not manual.endswith("\n"):
            manual += "\n"
        return manual + "\nIn nexus:\n" + family(tool)
    if name in BOOKS.get(tool, {}):
        return BOOKS[tool][name]
    topics = []
    for r in PORTS:
        if r["tool"] != tool:
            continue
        if r["verb"] == name:
            line = f"{r['tool']} {r['verb']}: {how(r)}\n"
            if tool in LIVE_MANUAL:
                line += LIVE_MANUAL[tool] + "\n"
            return line
        topics.append(r["verb"])
    raise Refused(f"unknown help topic {tool} {goq(name)}: {tool}'s topics are {', '.join(topics)}")


def catalog_summary():  # answer.go catalogSummary
    names = families()
    out = f"Catalog: {len(PORTS)} verbs in {len(names)} families (the summary; rows are long).\n"
    for f in names:
        count = {}
        for r in PORTS:
            if r["tool"] == f:
                count[r["status"]] = count.get(r["status"], 0) + 1
        statuses = ", ".join(f"{count[s]} {s}" for s in sorted(count))
        out += f"  {f}: {sum(count.values())} verbs ({statuses})\n"
    out += ('A family\'s rows: {"action":"catalog","tool":"<family>"}; one verb\'s: add "name". Every row: add "full":true '
            '(about 30 KB). The verbs by family with the tool that runs each: {"action":"help"}.\n')
    return out


def catalog(tool, name, full):  # main.go call, case "catalog"
    if not tool and not name and not full:
        return catalog_summary()
    out = ""
    for r in PORTS:
        if (not tool or r["tool"] == tool) and (not name or r["verb"] == name):
            out += f"{r['tool']} {r['verb']} — {r['status']}"
            if r.get("nexus"):
                out += f" — {r['nexus']}"
            out += f" — {r['scope']} — {r['evidence']}\n"
    if not out:
        raise Refused("unknown upstream tool or verb")
    return out


def unsupported(action, tool, name):  # main.go call, the last return
    return f"unsupported toolkit operation (action {goq(action)}, tool {goq(tool)}, name {goq(name)}): {OPERATIONS}"


EXPECTED = {}


def expect_file(name, data):
    if isinstance(data, str):
        data = data.encode()
    EXPECTED[name] = data
    return "expected/" + name


CASES = []


def case(cid, tool, args, src, *, caller="quill", is_error=False, text=None, text_file=None, calls=None, schema_level=False,
         real_time_seconds=None, note=None):
    c = {"id": cid, "tool": tool, "caller": caller, "args": args, "source": src}
    if note:
        c["note"] = note
    e = {"is_error": is_error}
    if schema_level:
        e["schema_level"] = True
    if text is not None:
        e["text"] = text
    if text_file is not None:
        e["text_file"] = text_file
    if calls is not None:
        e["calls"] = calls
    c["expect"] = e
    if real_time_seconds is not None:
        c["real_time_seconds"] = real_time_seconds
    CASES.append(c)


TK = "tools/toolkit/main.go"
HELP = "tools/toolkit/help.go"
ANS = "tools/toolkit/answer.go"
FLEET = "tools/toolkit/fleet.go"
TKDRV = "drivers/claude/src/toolkit.ts:6-10; drivers/claude/src/tool-helper.ts:58-93 (ok: stdout; error: stderr trimmed)"


def tk_ok(cid, args, out, src, **kw):
    fname = cid + ".txt"
    case(cid, "nexus_tools", args, f"{src}; {TKDRV}", text_file=expect_file(fname, out), **kw)


def tk_err(cid, args, msg, src, **kw):
    case(cid, "nexus_tools", args, f"{src}; {TKDRV}", is_error=True, text=msg, **kw)


NO_CALLS = []

# help
tk_ok("tk-help-all", {"action": "help"}, help_("", ""), f"{HELP}:105-112,33-82", calls=NO_CALLS)
tk_ok("tk-help-sprint", {"action": "help", "tool": "sprint"}, help_("sprint", ""),
      f"{HELP}:129-134 (no bundled manual: '' + In nexus + family + liveManual)", calls=NO_CALLS)
tk_ok("tk-help-go-cache-clean", {"action": "help", "tool": "go-cache-clean"}, help_("go-cache-clean", ""),
      f"{HELP}:129-134 (no manual at all)", calls=NO_CALLS)
tk_ok("tk-help-fleet", {"action": "help", "tool": "fleet"}, help_("fleet", ""), f"{HELP}:129-134 (bundled manual)",
      calls=NO_CALLS)
tk_ok("tk-help-fleet-rented", {"action": "help", "tool": "fleet", "name": "rented"}, help_("fleet", "rented"),
      f"{HELP}:136-138 (the verb's bundled manual, as is)", calls=NO_CALLS)
tk_ok("tk-help-sprint-take", {"action": "help", "tool": "sprint", "name": "take"}, help_("sprint", "take"),
      f"{HELP}:139-152 (catalog row + liveManual)", calls=NO_CALLS)
tk_ok("tk-help-name-check", {"action": "help", "name": "check"}, help_("", "check"),
      f"{HELP}:114-124 (every family with that verb)", calls=NO_CALLS)
for cid, t, n, src in [("tk-help-unknown-verb-in-family", "sprint", "zzz", f"{HELP}:139-153"),
                       ("tk-help-unknown-verb", "", "zzz", f"{HELP}:114-123")]:
    try:
        help_(t, n)
        raise SystemExit(cid + " did not refuse")
    except Refused as r:
        a = {"action": "help", "name": n}
        if t:
            a["tool"] = t
        tk_err(cid, a, str(r), src, calls=NO_CALLS)
case("tk-help-unknown-family", "nexus_tools", {"action": "help", "tool": "nope"},
     f"drivers/rpc/nexus_rpc/tools.json nexus_tools.inputSchema.tool.enum; helper text would be {HELP}:126-128",
     is_error=True, schema_level=True, calls=NO_CALLS)

# catalog
tk_ok("tk-catalog-summary", {"action": "catalog"}, catalog_summary(), f"{TK}:38-49; {ANS}:29-56", calls=NO_CALLS)
tk_ok("tk-catalog-go-cache-clean", {"action": "catalog", "tool": "go-cache-clean"}, catalog("go-cache-clean", "", False),
      f"{TK}:50-63 (rows: tool verb — status — nexus — scope — evidence)", calls=NO_CALLS)
tk_ok("tk-catalog-sprint-take", {"action": "catalog", "tool": "sprint", "name": "take"}, catalog("sprint", "take", False),
      f"{TK}:50-63", calls=NO_CALLS)
tk_ok("tk-catalog-full", {"action": "catalog", "full": True}, catalog("", "", True), f"{TK}:47-63 (every row)",
      calls=NO_CALLS)
tk_err("tk-catalog-unknown", {"action": "catalog", "tool": "sprint", "name": "zzz"}, "unknown upstream tool or verb",
       f"{TK}:60-62", calls=NO_CALLS)

# plays, show, schema
tk_ok("tk-plays", {"action": "plays", "tool": "fleet"}, show(ASSETS + "plays.txt"), f"{TK}:66-69", calls=NO_CALLS)
tk_err("tk-plays-no-tool", {"action": "plays"}, unsupported("plays", "", ""), f"{TK}:110,113-117", calls=NO_CALLS)
tk_ok("tk-show-health", {"action": "show", "tool": "fleet", "name": "health"},
      head(show(ASSETS + "fleet/health.yml"), "health.yml", False), f"{TK}:70-84 (name is the file without its extension); {ANS}:16-27 (under 16 KiB: whole)",
      calls=NO_CALLS)
tk_ok("tk-show-seat-head", {"action": "show", "tool": "fleet", "name": "seat"},
      head(show(ASSETS + "fleet/seat.yml"), "seat.yml", False), f"{TK}:70-84; {ANS}:16-27 (over 16 KiB: head + note)",
      calls=NO_CALLS)
tk_ok("tk-show-seat-full", {"action": "show", "tool": "fleet", "name": "seat", "full": True},
      show(ASSETS + "fleet/seat.yml"), f"{TK}:70-84; {ANS}:18-21 (full: whole)", calls=NO_CALLS)
tk_err("tk-show-unknown", {"action": "show", "tool": "fleet", "name": "nope"}, "unknown bundled fleet play or file",
       f"{TK}:83", calls=NO_CALLS)
tk_err("tk-show-no-name", {"action": "show", "tool": "fleet"}, unsupported("show", "fleet", ""), f"{TK}:71,110",
       calls=NO_CALLS)
tk_ok("tk-schema-config", {"action": "schema", "tool": "config"}, head(show(ASSETS + "schema.sql"), "schema.sql", False),
      f"{TK}:85-89", calls=NO_CALLS)
tk_err("tk-schema-no-tool", {"action": "schema"}, unsupported("schema", "", ""),
       f"{TK}:110,113-117 (Emma 2026-12-02: the refusal names every operation)", calls=NO_CALLS)

# plan / check / probe: the stubs (python3.13 = the release's fleet controller, nexus-sandbox beside nexus-tools)
FLEET_ENV = {"PATH": "/usr/bin:/bin", "LANG": "C.UTF-8", "ANSIBLE_CONFIG": "{fleet_root}/ansible.cfg",
             "ANSIBLE_COLLECTIONS_PATH": "{fleet_root}/collections", "ANSIBLE_NOCOLOR": "1"}
PB = ["-IB", "-m", "ansible.cli.playbook"]
plan_out = "\nplaybook: health\n\n  play #1 (all): health\tTAGS: []\n    tasks:\n      ping\tTAGS: []\n"
case("tk-plan-health", "nexus_tools", {"action": "plan", "tool": "fleet", "name": "health"}, f"{FLEET}:15-57; {TK}:90-93",
     text=plan_out, calls=[{"program": "python3.13", "argv": PB + ["--list-tasks", "-i", "{fleet_root}/inventory.ini",
                                                                     "{fleet_root}/plays/health.yml"], "env": FLEET_ENV}])
case("tk-plan-fails", "nexus_tools", {"action": "plan", "tool": "fleet", "name": "seat"}, f"{FLEET}:52-55",
     is_error=True, text="fleet controller: exit status 4 ERROR! seat: boom",
     calls=[{"program": "python3.13", "argv": PB + ["--list-tasks", "-i", "{fleet_root}/inventory.ini",
                                                     "{fleet_root}/plays/seat.yml"], "env": FLEET_ENV}])
tk_err("tk-plan-unknown-play", {"action": "plan", "tool": "fleet", "name": "nope"}, "unknown fleet operation or play",
       f"{FLEET}:25-32,44-47", calls=NO_CALLS)
case("tk-check-fleet", "nexus_tools", {"action": "check", "tool": "fleet"}, f"{FLEET}:40-43,51",
     text="ansible-playbook [core 2.18.1]\n",
     calls=[{"program": "python3.13", "argv": PB + ["--version"], "env": FLEET_ENV}])
tk_err("tk-check-fleet-named", {"action": "check", "tool": "fleet", "name": "health"}, "unknown fleet operation or play",
       f"{FLEET}:41-47 (check takes no name)", calls=NO_CALLS)
case("tk-check-sandbox", "nexus_tools", {"action": "check", "tool": "sandbox"}, f"{TK}:94-107",
     text="sandbox backend: stub-wall ok\n",
     calls=[{"program": "nexus-sandbox", "argv": ["check"], "env": {"PATH": "/usr/bin:/bin", "HOME": None}}])
case("tk-probe-sandbox-fails", "nexus_tools", {"action": "probe", "tool": "sandbox"}, f"{TK}:103-106",
     is_error=True, text="sandbox probe failed: probe: wall missing (exit status 3)",
     calls=[{"program": "nexus-sandbox", "argv": ["probe"], "env": {"PATH": "/usr/bin:/bin", "HOME": None}}])
tk_err("tk-probe-fleet", {"action": "probe", "tool": "fleet"}, unsupported("probe", "fleet", ""), f"{TK}:91,110",
       calls=NO_CALLS)
tk_err("tk-check-sandbox-named", {"action": "check", "tool": "sandbox", "name": "x"}, unsupported("check", "sandbox", "x"),
       f"{TK}:94,110", calls=NO_CALLS)
case("tk-unknown-action", "nexus_tools", {"action": "zap"}, "drivers/rpc/nexus_rpc/tools.json nexus_tools.inputSchema.action.enum",
     is_error=True, schema_level=True, calls=NO_CALLS)

# ---------------------------------------------------------------- nexus_sprint (tools/sprint, drivers/claude/src/sprint.ts)

SP = "tools/sprint/main.go"
SPDRV = "drivers/claude/src/sprint.ts:21-29; drivers/claude/src/tool-helper.ts:58-93 (ok: stdout; error: stderr trimmed)"


def hook_fix(verb, role):  # main.go hookFix
    return ("nexus: nexus did not hook you in: it never hooks you in, takes a seat or picks a role for you; it "
            "only keeps a hook you made when your bus hook starts again. nova-sprint %s needs your sprint hook, and yours is "
            "not current (you unhooked, or your nexus bus hook started again and has not yet claimed your name, or keeping "
            "your hook was refused). If you mean to act in the sprint, hook in yourself, in the role you mean to "
            "hold (nova-sprint has %s for your row): nexus_sprint {\"action\":\"hook\",\"args\":[\"--role\",\"%s\"]}, then "
            "%s again. show, queue, check and next need no hook.\n") % (verb, role, role, verb)


def exited(out, code):  # main.go main: stderr = out + "\nnova-sprint exited N\n"; the driver trims it
    return (out + f"\nnova-sprint exited {code}\n").strip()


ACT = {"NOVA_SPRINT_AS": "quill", "NOVA_SPRINT_BUS_OWNER": "nexus-server"}  # rehook.go actingEnv
COLD = {"NOVA_SPRINT_AS": None, "NOVA_SPRINT_BUS_OWNER": None}


def sp(cid, args, src, **kw):
    case(cid, "nexus_sprint", args, f"{src}; {SPDRV}", **kw)


def call(argv, env):
    return {"program": "nova-sprint", "argv": argv, "env": env}


sp("sp-take", {"action": "take", "args": ["c1@2"]},
   f"{SP}:115-123 (verb words, args, then --as <caller>); tools/sprint/unseen.go:31-48 + tools/capabilities/hints.go:20-71 (next: hint as the nexus_sprint call)",
   text='TOOK c1@2 as quill\nnext: nexus_sprint {"action":"finish","args":["c1@2"]}\n',
   calls=[call(["take", "c1@2", "--as", "quill"], ACT)])
sp("sp-help-cold", {"action": "help"}, f"{SP}:54,115-123,403-406 (help and version: no --as, no acting env)",
   text="nova-sprint (stub): verbs take, land, hold, hook, next, wake, show, stream add, add, work next\n",
   calls=[call(["help"], COLD)])
sp("sp-multiword-verb", {"action": "stream add", "args": ["s1"]}, f"{SP}:117 (strings.Fields(verb))",
   text="STREAM s1 added\n", calls=[call(["stream", "add", "s1", "--as", "quill"], ACT)])
sp("sp-wake-stdin", {"action": "wake", "stdin": "bus message 1"}, f"{SP}:148-150,396-401 (stdin only for wake)",
   text="WOKE bus message 1\n", calls=[call(["wake", "--as", "quill"], ACT)])
sp("sp-unseen-line", {"action": "next"}, "tools/sprint/unseen.go:18-48",
   text=("UNSEEN 2 judgements open, oldest 3h: nexus keeps your bus hook and shows you each NEEDS YOU as a turn, so "
         "nothing is missing from your wake: these judgements wait for your answer. nexus_sprint next lists them; "
         "nexus_sprint judge <id> <choice> --reason <why> answers one\n"
         'j1 c7@1 needs a choice\nnext: nexus_sprint {"action":"judge","args":["j1","yes","--reason","ok"]}\n'),
   calls=[call(["next", "--as", "quill"], ACT)])
refused = "SPRINT REFUSED take c-hook@1: hook in first: nova-sprint hook --as quill --role worker\n"
sp("sp-hook-in-first-worker", {"action": "take", "args": ["c-hook@1"]},
   f"{SP}:414-436,441-448 (the refusal goes back with the hook call the AI makes itself; nexus runs no hook)",
   is_error=True, text=exited(refused + hook_fix("take", "worker"), 1),
   calls=[call(["take", "c-hook@1", "--as", "quill"], ACT), call(["help", "take"], COLD)])
sp("sp-coordinator-verb-from-worker-row", {"action": "land", "args": ["c-hook@1"]}, f"{SP}:429-435,572-588",
   is_error=True,
   text=exited("SPRINT REFUSED land: land is the coordinator's verb (nova-sprint help land: who: coordinator) and your "
               "sprint row is a worker's, so hooking in as a worker would not let you run it. Ask the coordinator, or read "
               "the record with nexus_sprint show.\n", 1),
   calls=[call(["land", "c-hook@1", "--as", "quill"], ACT), call(["help", "land"], COLD)])
sp("sp-hook-in-first-coordinator", {"action": "hold", "args": ["c-coord@1"]}, f"{SP}:421-436 (role coordinator: no help lookup)",
   is_error=True,
   text=exited("SPRINT REFUSED hold c-coord@1: hook in first: nova-sprint hook --as quill --role coordinator\n"
               + hook_fix("hold", "coordinator"), 1),
   calls=[call(["hold", "c-coord@1", "--as", "quill"], ACT)])
sp("sp-work-board-no-fix", {"action": "work next"}, f"{SP}:421-424,605-607 (work board: passed through as is)",
   is_error=True, text=exited("SPRINT REFUSED work next: hook in first: nova-sprint hook --as quill --role worker\n", 1),
   calls=[call(["work", "next", "--as", "quill"], ACT)])
sp("sp-refusal-for-another-ai", {"action": "finish", "args": ["c-other@1"]}, f"{SP}:367-375 (names wren, not the caller)",
   is_error=True, text=exited("SPRINT REFUSED finish c-other@1: hook in first: nova-sprint hook --as wren --role worker\n", 1),
   calls=[call(["finish", "c-other@1", "--as", "quill"], ACT)])
sp("sp-hook-verb-no-fix", {"action": "hook", "args": ["--role", "worker"]}, f"{SP}:418-420 (hook and unhook: as is)",
   is_error=True, text=exited("HOOK REFUSED quill: hook in first: nova-sprint hook --as quill --role worker\n", 1),
   calls=[call(["hook", "--role", "worker", "--as", "quill"], ACT)])
sp("sp-exit-status-passes", {"action": "show", "args": ["zz"]}, f"{SP}:528-532 (nova-sprint's status is the helper's)",
   is_error=True, text=exited("no record zz\n", 3), calls=[call(["show", "zz", "--as", "quill"], ACT)])
sp("sp-brief-relative", {"action": "add", "args": ["--stream", "s1", "--brief-file", "brief.md", "--dry-run"]},
   f"{SP}:221-282,285-311 (a relative path is taken from the caller's directory)",
   text="BRIEF OK {workdir}/brief.md\n",
   calls=[call(["add", "--stream", "s1", "--brief-file", "{workdir}/brief.md", "--dry-run", "--as", "quill"], ACT)])
sp("sp-brief-outside", {"action": "add", "args": ["--stream", "s1", "--brief-file", "/etc/hosts", "--dry-run"]},
   f"{SP}:304-306", is_error=True,
   text="/etc/hosts is outside your directory, {workdir}: nova-sprint reads and writes only files of yours", calls=NO_CALLS)
sp("sp-brief-tilde", {"action": "add", "args": ["--stream", "s1", "--brief-file", "~/brief.md", "--dry-run"]},
   f"{SP}:293-295", is_error=True, text="~/brief.md: give the path from your own directory, {workdir}, without ~",
   calls=NO_CALLS)
sp("sp-brief-admin-as-given", {"action": "add", "args": ["--stream", "s1", "--brief-file", "/etc/hosts", "--dry-run"]},
   f"{SP}:221-224 (the admin's arguments go as given)", caller="marlow", text="BRIEF OK /etc/hosts\n",
   calls=[call(["add", "--stream", "s1", "--brief-file", "/etc/hosts", "--dry-run", "--as", "marlow"],
               {"NOVA_SPRINT_AS": "marlow", "NOVA_SPRINT_BUS_OWNER": "nexus-server"})])
for cid, args in [("sp-as-refused", ["c1@2", "--as", "wren"]), ("sp-as-eq-refused", ["c1@2", "--AS=wren"]),
                  ("sp-as-single-dash-refused", ["c1@2", "-as", "wren"])]:
    sp(cid, {"action": "take", "args": args}, f"{SP}:51,135-137 (every spelling of --as)", is_error=True,
       text="--as is the calling AI, set by nexus; leave it out", calls=NO_CALLS)
sp("sp-double-dash-refused", {"action": "take", "args": ["--", "c1@2"]}, f"{SP}:138-139", is_error=True,
   text="-- is refused: nova-sprint's flags go anywhere in the arguments", calls=NO_CALLS)
sp("sp-internal-mode-refused", {"action": "take", "args": ["--internal-rehook"]}, f"{SP}:141-142", is_error=True,
   text="--internal-rehook is nova-sprint's own internal mode, not a verb", calls=NO_CALLS)
sp("sp-stdin-not-wake", {"action": "take", "args": ["c1@2"], "stdin": "x"}, f"{SP}:148-150", is_error=True,
   text="stdin is only for wake (the bus message it reads), not take", calls=NO_CALLS)
for v in ["worker", "dash", "run now"]:
    sp("sp-service-verb-" + v.replace(" ", "-"), {"action": v}, "drivers/claude/src/sprint.ts:14,24-25 (before the helper)",
       is_error=True, text="run, worker and dash are the server's services", calls=NO_CALLS)
sp("sp-verb-pattern", {"action": "Take"}, "drivers/rpc/nexus_rpc/tools.json nexus_sprint.inputSchema.action.pattern; helper text would be "
   f"{SP}:128-130", is_error=True, schema_level=True, calls=NO_CALLS)

# ---------------------------------------------------------------- nexus_go_cache_clean (tools/nova, drivers/claude/src/nova.ts)

NV = "tools/nova/args.go"
NVDRV = "drivers/claude/src/nova.ts:97-123 (text: 'Exit N' newline then the output; error when N is not 0)"
ZONE = "2026-12-15T09:30:00+0000"


def gc_lines(verb, cache, age):
    return f"{ZONE} {verb} {cache} 3 files 12KiB unchanged {age}m\n{ZONE} {verb}-DONE bench-1 12KiB age={age}m\n"


def gc_call(env):
    return {"program": "nova-go-cache-clean", "argv": [], "env": env}


def gc(cid, args, src, **kw):
    case(cid, "nexus_go_cache_clean", args, f"{src}; {NVDRV}", **kw)


NOT_SET = {"DISK_CLEAN_AGE_MIN": None, "DISK_CLEAN_PRESSED_MIN": None, "DISK_WARN_PCT": None}
gc("gc-dry-run", {"action": "dry-run", "cache": "{cache}"},
   f"{NV}:199-238; tools/nova/main.go:235-240 (TZ=UTC: the stub's %z reads +0000)",
   text="Exit 0\n" + gc_lines("WOULD", "{cache}", 2880),
   calls=[gc_call({"DISK_CLEAN_CACHE": "{cache}", "DISK_CLEAN_DRY": "1", "TZ": "UTC", **NOT_SET})])
gc("gc-clean-settings", {"action": "clean", "cache": "{cache}", "ageMinutes": 60, "pressedMinutes": 10, "warnPercent": 90},
   f"{NV}:217-230 (each setting is its environment variable)", text="Exit 0\n" + gc_lines("CLEAN", "{cache}", 60),
   calls=[gc_call({"DISK_CLEAN_CACHE": "{cache}", "DISK_CLEAN_DRY": None, "TZ": "UTC", "DISK_CLEAN_AGE_MIN": "60",
                   "DISK_CLEAN_PRESSED_MIN": "10", "DISK_WARN_PCT": "90"})])
gc("gc-age-zero", {"action": "clean", "cache": "{cache}", "ageMinutes": 0}, f"{NV}:221-230 (0 is given, not left out)",
   text="Exit 0\n" + gc_lines("CLEAN", "{cache}", 0),
   calls=[gc_call({"DISK_CLEAN_CACHE": "{cache}", "DISK_CLEAN_AGE_MIN": "0", "DISK_CLEAN_DRY": None})])
gc("gc-trailing-slash-cleaned", {"action": "dry-run", "cache": "{cache}/"}, f"{NV}:165,187 (filepath.Clean)",
   text="Exit 0\n" + gc_lines("WOULD", "{cache}", 2880),
   calls=[gc_call({"DISK_CLEAN_CACHE": "{cache}", "DISK_CLEAN_DRY": "1"})])
gc("gc-timeout-seconds-not-passed", {"action": "dry-run", "cache": "{cache}", "timeoutSeconds": 30},
   "drivers/claude/src/nova.ts:99-108 (the helper never sees timeoutSeconds)",
   text="Exit 0\n" + gc_lines("WOULD", "{cache}", 2880),
   calls=[gc_call({"DISK_CLEAN_CACHE": "{cache}", "DISK_CLEAN_DRY": "1"})])
NOT_CACHE = ("is not a Go build cache (an absolute path holding the README the go command writes there); give the "
             "directory `go env GOCACHE` prints")
gc("gc-relative-cache-refused", {"action": "dry-run", "cache": "go-build"}, f"{NV}:159-163; tools/nova/main.go:173-176",
   is_error=True, text=f'Exit 2\nnexus-nova: go-cache-clean: cache: "go-build" {NOT_CACHE}\n', calls=NO_CALLS)
gc("gc-not-a-cache-refused", {"action": "clean", "cache": "{notcache}"}, f"{NV}:166-187 (no README with the go command's mark)",
   is_error=True, text=f'Exit 2\nnexus-nova: go-cache-clean: cache: "{{notcache}}" {NOT_CACHE}\n', calls=NO_CALLS)
gc("gc-command-fails", {"action": "dry-run", "cache": "{cache}", "warnPercent": 1}, "tools/nova/main.go:261-265 (the command's own exit)",
   is_error=True, text="Exit 1\nnova-go-cache-clean: df failed on {cache}\n",
   calls=[gc_call({"DISK_CLEAN_CACHE": "{cache}", "DISK_WARN_PCT": "1"})])
gc("gc-timed-out", {"action": "dry-run", "cache": "{cache}", "ageMinutes": 99999, "timeoutSeconds": 1},
   "drivers/claude/src/nova.ts:121-123 (a timeout says so, with its limit; never a failure)", is_error=True,
   text=("Exit timeout\nTimed out after 1 s (the limit), killed: nexus-nova go-cache-clean was ended when its timeoutSeconds "
         "ran out. Run it again with a higher timeoutSeconds (any length; there is no upper limit).\n"),
   calls=[gc_call({"DISK_CLEAN_CACHE": "{cache}", "DISK_CLEAN_AGE_MIN": "99999"})], real_time_seconds=1)
for cid, args, why in [("gc-action-enum", {"action": "zap", "cache": "{cache}"}, "action.enum"),
                       ("gc-cache-required", {"action": "dry-run"}, "required"),
                       ("gc-age-negative", {"action": "clean", "cache": "{cache}", "ageMinutes": -1}, "ageMinutes.minimum"),
                       ("gc-warn-over-100", {"action": "clean", "cache": "{cache}", "warnPercent": 101}, "warnPercent.maximum"),
                       ("gc-unknown-key", {"action": "clean", "cache": "{cache}", "args": ["x"]}, "additionalProperties")]:
    gc(cid, args, f"drivers/rpc/nexus_rpc/tools.json nexus_go_cache_clean.inputSchema {why}", is_error=True,
       schema_level=True, calls=NO_CALLS)

# ---------------------------------------------------------------- write

schemas = {k: TOOLS_JSON[k]["inputSchema"] for k in ("nexus_sprint", "nexus_tools", "nexus_go_cache_clean")}
os.makedirs(os.path.join(HERE, "expected"), exist_ok=True)
for name, data in EXPECTED.items():
    with open(os.path.join(HERE, "expected", name), "wb") as f:
        f.write(data)
with open(os.path.join(HERE, "schemas.json"), "w") as f:
    json.dump({"source": f"drivers/rpc/nexus_rpc/tools.json at {COMMIT}", "tools": schemas}, f, indent=1, ensure_ascii=False)
    f.write("\n")
with open(os.path.join(HERE, "cases.json"), "w") as f:
    json.dump({"card": "ws-tools", "v1": f"main {COMMIT}", "callers": {"quill": {"admin": False}, "marlow": {"admin": True}},
               "cases": CASES}, f, indent=1, ensure_ascii=False)
    f.write("\n")
print(f"{len(CASES)} cases, {len(EXPECTED)} expected files")
