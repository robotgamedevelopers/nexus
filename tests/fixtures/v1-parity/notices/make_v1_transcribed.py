"""Writes notify.jsonl and prompt.jsonl: v1 behaviour (release v1.0.80, 6f6b54693) that lives in the Hub and the
drivers, so cannot be run standalone the way gen_v1_notes_fixture.cpp runs FriendNotes. Every string below is
transcribed from the source lines cited on its case, which are main 01058c7a's (v1.0.73); the cited text is the same
at v1.0.80 except the kind list, which gained stalled. Synthetic names only.
Run with `python3 -I make_v1_transcribed.py` in this directory."""
import json

KINDS = ["working", "turn-ended", "session-broke", "off-duty", "stopped", "credits", "credits-low", "online",
         "account", "model", "goal", "compaction", "ai-added", "ai-removed", "restart", "delivery",
         "wake-from-others", "blocked", "stalled"]  # v1.0.80 src/sync/friend_notes.cpp:12-14 (stalled: 86902f63b)


def shown(off):
    """Hub::busStatus notify answer (src/sync/hub.cpp:1091-1098): on and off lists in NoteKind order."""
    on = [k for k in KINDS if k not in off]
    offl = [k for k in KINDS if k in off]
    return ("Friend notes you get: " + (", ".join(on) or "none") + ".\nOff: " + (", ".join(offl) or "none") + ".")


NO_KIND = 'No kind named "{}". The kinds: ' + ", ".join(KINDS) + "."
BOTH = "Give the notify action one of on or off, or neither to see your settings."

# One sequence per caller AI; `off` is the state v1 holds after each call. Cases run in order, state carries.
notify = []
off = set()


def call(cid, args, text, cites, is_error=False, text_any=False):
    notify.append({"id": cid, "caller": "bo", "tool": "nexus_bus_status", "arguments": args,
                   "expect": {"is_error": is_error, "text": None if text_any else text}, "cites": cites})


call("show-default", {"action": "notify"}, shown(off), "hub.cpp:1059-1098")
off |= {"goal", "model", "blocked"}
call("off-three-said-in-kind-order", {"action": "notify", "off": "goal,model,blocked"}, shown(off),
     "hub.cpp:1066-1098; tests/store/durable_test.cpp:1705")
call("show-after-off", {"action": "notify"}, shown(off), "hub.cpp:1091-1098")
off -= {"model", "blocked"}
call("on-two", {"action": "notify", "on": "model,blocked"}, shown(off), "hub.cpp:1081; durable_test.cpp:1723")
call("off-already-off-no-change", {"action": "notify", "off": "goal"}, shown(off), "hub.cpp:1081-1088")
call("on-already-on-no-change", {"action": "notify", "on": "working"}, shown(off), "hub.cpp:1081-1088")
call("unknown-kind-refused-with-list", {"action": "notify", "off": "pips"}, NO_KIND.format("pips"),
     "hub.cpp:1073-1078; durable_test.cpp:1708")
call("removed-kind-human-refused", {"action": "notify", "off": "human"}, NO_KIND.format("human"),
     "hub.cpp:1073-1078; durable_test.cpp:1710-1713")
call("one-unknown-refuses-whole-list", {"action": "notify", "off": "working,pips"}, NO_KIND.format("pips"),
     "hub.cpp:1069-1080 (returns before any commit)")
call("show-unchanged-after-refusals", {"action": "notify"}, shown(off), "hub.cpp:1091-1098")
off |= set(KINDS)
call("off-every-kind", {"action": "notify", "off": ",".join(KINDS)}, shown(off), "hub.cpp:1091-1098")
off -= {"stopped"}
call("on-one-from-none", {"action": "notify", "on": "stopped"}, shown(off), "hub.cpp:1081")
off = set()
call("on-every-kind", {"action": "notify", "on": ",".join(reversed(KINDS))}, shown(off), "hub.cpp:1081")
off |= {"wake-from-others"}
call("off-wake-from-others-is-a-setting", {"action": "notify", "off": "wake-from-others"}, shown(off),
     "friend_notes.h:83-90; hub.cpp:1059-1098")
call("on-and-off-together-refused", {"action": "notify", "on": "goal", "off": "model"}, BOTH,
     "drivers/claude/src/bus-sender.ts:54-55", is_error=True)
call("on-with-other-action-refused", {"action": "who", "on": "goal"}, BOTH,
     "drivers/claude/src/bus-sender.ts:54-55", is_error=True)
call("bad-kind-shape-refused", {"action": "notify", "off": "Turn-Ended"}, None,
     "tools.json on/off pattern ^[a-z-]+(?:,[a-z-]+)*$; drivers/rpc/nexus_rpc/bus_tool.py:79,145-148",
     is_error=True, text_any=True)
call("trailing-comma-refused", {"action": "notify", "off": "goal,"}, None,
     "tools.json pattern; drivers/rpc/test_driver.py:2751-2752", is_error=True, text_any=True)
call("over-256-refused", {"action": "notify", "off": "x" * 257}, None,
     "tools.json maxLength 256; drivers/rpc/test_driver.py:2752", is_error=True, text_any=True)
call("show-unchanged-after-driver-refusals", {"action": "notify"}, shown(off), "hub.cpp:1091-1098")

# Restart keeps the choice (store key nexus:notify:<ai>:<kind>, hub.cpp:1084-1088; durable_test.cpp:1716-1723).
notify.append({"id": "kept-across-restart", "caller": "bo", "op": "restart_server",
               "cites": "hub.cpp:1084-1088; durable_test.cpp:1716-1723", "expect": None})
call("show-after-restart", {"action": "notify"}, shown(off), "hub.cpp:1062-1064; durable_test.cpp:1720-1722")
# Each AI its own settings.
notify.append({"id": "other-ai-unaffected", "caller": "cy", "tool": "nexus_bus_status",
               "arguments": {"action": "notify"}, "expect": {"is_error": False, "text": shown(set())},
               "cites": "hub.cpp:1062-1064 (notifyOff(ai), per AI)"})

HEADING = "\n\nnexus friend status (from nexus itself; no reply is needed):"
WAKE = "nexus friend status (from nexus itself; no reply is needed)\n\n"
N1 = "New AI joined: cy (harness claude, model opus). Say hello."
N2 = "Your friends since your last turn:\n- ada started working."

prompt = [
    {"id": "turn-prompt-one-note", "op": "turn_prompt", "text": "hello", "notes": [N2],
     "expect": "hello" + HEADING + "\n\n" + N2,
     "cites": "friend_notes.h:69-71 kNotesHeading; hub.cpp:1546-1550 notesBlock; hub.cpp:1836; durable_test.cpp:1700"},
    {"id": "turn-prompt-two-notes", "op": "turn_prompt", "text": "hello", "notes": [N1, N2],
     "expect": "hello" + HEADING + "\n\n" + N1 + "\n\n" + N2, "cites": "hub.cpp:1546-1550"},
    {"id": "turn-prompt-no-notes", "op": "turn_prompt", "text": "hello", "notes": [], "expect": "hello",
     "cites": "hub.cpp:1547"},
    {"id": "bus-message-carries-notes-after-its-header", "op": "turn_prompt",
     "text": "from ada: Hi\n\nA word.", "notes": [N2],
     "expect": "from ada: Hi\n\nA word." + HEADING + "\n\n" + N2,
     "cites": "hub.cpp:1829-1836 (its header stays its first line)"},
    {"id": "wake-for-ai-added", "op": "wake_message", "notes": [N1],
     "expect": {"sender": "friends", "display_body": N1, "body": WAKE + N1},
     "cites": "hub.cpp:1553-1572 wakeWithNotes, deliverBus(to, key, sender=\"friends\", displayBody, promptBody) hub.cpp:1772-1774; friend_notes.cpp:399-404"},
    {"id": "wake-two-notes", "op": "wake_message", "notes": [N1, N2],
     "expect": {"sender": "friends", "display_body": N1 + "\n\n" + N2, "body": WAKE + N1 + "\n\n" + N2},
     "cites": "hub.cpp:1559-1568"},
    {"id": "never-drawn-for-the-person", "op": "conversation_entry", "text": "hello", "notes": [N2],
     "expect": "hello",
     "cites": "hub.cpp:1838-1854; durable_test.cpp:1702 (the entry is person:hello, no nexus/friends)"},
    {"id": "slash-command-carries-none", "op": "rides_on", "kind": "person-prompt", "text": "/model sonnet",
     "expect": False, "cites": "hub.cpp:605-606"},
    {"id": "person-prompt-carries", "op": "rides_on", "kind": "person-prompt", "text": "hello", "expect": True,
     "cites": "hub.cpp:603-609"},
    {"id": "not-into-a-running-turn", "op": "rides_on", "kind": "person-prompt", "text": "hello",
     "turn_running": True, "expect": False, "cites": "hub.cpp:1521-1527 notesGivable"},
    {"id": "not-behind-queued", "op": "rides_on", "kind": "person-prompt", "text": "hello", "queued": 1,
     "expect": False, "cites": "hub.cpp:1521-1527"},
    {"id": "refused-delivery-keeps-them", "op": "rides_on", "kind": "bus-message", "text": "hi",
     "commit_refused": True, "expect": "kept",
     "cites": "hub.cpp:1849-1851 (given only once accepted); friend_notes.cpp:376-380"},
]

with open("notify.jsonl", "w") as f:
    for c in notify:
        f.write(json.dumps(c, ensure_ascii=False, separators=(",", ":")) + "\n")
with open("prompt.jsonl", "w") as f:
    for c in prompt:
        f.write(json.dumps(c, ensure_ascii=False, separators=(",", ":")) + "\n")
