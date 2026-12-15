"""Each tab session's model and effort, as another AI reads them, end to end (docs/peer-talk.md, "show sessions"): a real
nexus-server process, its store on disk, the AIs' drivers the fake harness (nexus_fake_driver, a script) with a model
catalog on disk, and a window (merge_probe) linked as a window links; the server and window as
tests/server/merge_functional.py runs them.

    session_settings_functional.py <nexus-server> <fake driver> <merge_probe> <socket temp dir>

ada has two tabs: one on the harness's default, one the person sets with /model and then, mid-session, /effort. bea's
turn asks the bus (`show sessions ada 0`, `who ada`) after each change; each answer reaches the fake harness as its
bus-result, which it echoes to the server's output. The answers name each tab with its model and effort as it runs
then, and asking changes nothing.
"""

import json
import os
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from merge_functional import HEX, Nexus, read  # noqa: E402

CATALOG = {
    "order": ["one", "two"],
    "models": {"one": ["low", "high"], "two": ["low", "high"]},
    "resolved": {"one": "fake-one-1.0"},
    "default": "two",
    "default_efforts": {"one": "low", "two": "high"},
}


def script(home):
    h = str(home)
    done = 'emit {"kind":"done","outcome":"ok"}'
    return "\n".join([
        'emit {"kind":"hello","protocol":1,"harness":"codex","features":["limit","native-bus"]}',
        'emit {"kind":"credential","billing":"subscription","plan":"fixture"}',
        "option cycle",
        "option echo-input",
        "prompt ask-sessions",
        f"record-send {h}/turns",
        'emit {"kind":"bus-query","nonce":"' + HEX + '","action":"show sessions ada 0"}',
        'emit {"kind":"bus-query","nonce":"' + HEX + '","action":"who ada"}',
        done,
        "send",
        f"record-send {h}/turns",
        done,
    ]) + "\n"


def answers(n):
    """Every bus-result the fake harness read, in order: its receipt, the answer's text."""
    found = []
    for line in read(n.home / "server-output").splitlines():
        at = line.find('{"kind":"bus-result"')
        if at < 0:
            continue
        try:
            found.append(json.loads(line[at:])["receipt"])
        except (ValueError, KeyError):
            continue
    return found


def ask(n, asker):
    """bea's turn asks show sessions and who ada; the two new answers."""
    before = len(answers(n))
    n.send(asker, "ask-sessions")
    got = n.until(lambda: answers(n)[before:before + 2] if len(answers(n)) >= before + 2 else None,
                  "the answers to show sessions and who ada")
    n.idle(asker)
    return got


def row(table, address):
    for line in table.splitlines():
        fields = line.split("\t")
        if len(fields) == 6 and fields[3] == address:
            return fields[4], fields[5]
    raise AssertionError(f"no row for {address} in:\n{table}")


def session_line(who, address):
    for line in who.splitlines():
        fields = line.split("\t")
        # #1919: each session line ends with its pip, since when and why (docs/coming-back.md).
        if len(fields) == 7 and fields[1] == "session" and fields[2] == address:
            assert fields[6].startswith(("pip blue", "pip grey", "pip red")), line
            return fields[4], fields[5]
    raise AssertionError(f"no session line for {address} in:\n{who}")


def run(n):
    n.start()
    x, y = n.create("ada"), n.create("ada")
    b = n.create("bea")
    ax, ay = f"nexus-ada-{x}", f"nexus-ada-{y}"

    # Both of ada's tabs on the harness's default: the catalog names it, and its default effort.
    table, who = ask(n, b)
    assert table.splitlines()[0] == "ID\tAI\tTab name\tAddress\tModel\tEffort", table
    assert row(table, ax) == ("default (two)", "default (high)"), table
    assert row(table, ay) == ("default (two)", "default (high)"), table
    assert f"nexus-bea-{b}" not in table, table
    assert session_line(who, ax) == ("model default (two)", "effort default (high)"), who
    assert session_line(who, ay) == ("model default (two)", "effort default (high)"), who
    assert who.index(ax) < who.index(ay), who

    # The person sets y's model: its full id, and that model's default effort.
    n.send(y, "/model one")
    table, who = ask(n, b)
    assert row(table, ay) == ("one (fake-one-1.0)", "default (low)"), table
    assert row(table, ax) == ("default (two)", "default (high)"), table
    assert session_line(who, ay) == ("model one (fake-one-1.0)", "effort default (low)"), who

    # Mid-session, its effort.
    n.send(y, "/effort high")
    table, who = ask(n, b)
    assert row(table, ay) == ("one (fake-one-1.0)", "high"), table
    assert session_line(who, ay) == ("model one (fake-one-1.0)", "effort high"), who
    assert row(table, ax) == ("default (two)", "default (high)"), table

    # Asking changed nothing: every answer is tab-separated with no empty field, and no prompt reached ada.
    for text in (table, who):
        assert "\t\t" not in text and not any(line.endswith("\t") for line in text.splitlines()), text
    assert "ask-sessions" in n.turns()


def main():
    binary, driver, probe, temp = sys.argv[1:5]
    os.makedirs(temp, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="settings-", dir=temp) as directory:
        n = Nexus(Path(directory), binary, driver, probe)
        (n.home / "script").write_text(script(n.home))
        catalogs = n.state / "catalogs"
        catalogs.mkdir(mode=0o700)
        # The sessions' harness as the server names it: with no accounts configured, a session's harness is the
        # default one (claude) whichever driver runs it; the catalog under both names, so the test holds either way.
        for harness in ("claude", "codex"):
            (catalogs / f"{harness}.json").write_text(json.dumps(CATALOG))
        try:
            run(n)
        finally:
            n.stop()
    print("session_settings_functional: ok")


if __name__ == "__main__":
    main()
