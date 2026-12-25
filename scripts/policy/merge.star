"""/merge and /close all's words (v1.0.80 docs/merge.md and policy/rules/server/conversation.star)."""

def merge_usage():
    return "Use /merge on its own: it merges every session of this AI into one."

def close_all_usage():
    return "/close takes nothing after it but all: /close all closes every session of this AI."

def merge_notice(ai, count):
    return "Merged " + str(count) + " sessions of " + ai + " into one."

def merge_opening(ai, new_id, sources):
    names = []
    for sid in sources:
        names.append(ai + "." + str(sid))
    tail = "v2 keeps each archived session loadable with Command-L"
    tail += "; no summary pass ran over the merged transcript yet."
    return "You are " + ai + "." + str(new_id) + ". You have now merged into one session, from " + ", ".join(names) + ".\n\n" + tail

def merge_failed(stopped, dropped):
    text = "The merge could not finish. It stopped work in "
    text += ", ".join(stopped) + "; that work does not start again by itself."
    if dropped == 1:
        text += " One dropped prompt was queued again in the sessions that came back."
    if dropped > 1:
        text += " " + str(dropped) + " dropped prompts were queued again in the sessions that came back."
    return text

def close_all_failed(stopped, dropped):
    text = "The close-all could not finish. It stopped work in "
    text += ", ".join(stopped) + "; that work does not start again by itself."
    if dropped == 1:
        text += " One dropped prompt was queued again in the sessions that came back."
    if dropped > 1:
        text += " " + str(dropped) + " dropped prompts were queued again in the sessions that came back."
    return text

def close_all_notice(ai):
    return "Closed all sessions of " + ai + ". This is a fresh session."

def test_merge():
    if merge_usage() != "Use /merge on its own: it merges every session of this AI into one.":
        fail("merge usage")
    if close_all_usage() != "/close takes nothing after it but all: /close all closes every session of this AI.":
        fail("close all usage")
    if merge_notice("alpha", 2) != "Merged 2 sessions of alpha into one.":
        fail("merge notice")
    want_opening = "You are alpha.9. You have now merged into one session, from alpha.3, alpha.4.\n\n"
    want_opening += "v2 keeps each archived session loadable with Command-L"
    want_opening += "; no summary pass ran over the merged transcript yet."
    if merge_opening("alpha", 9, [3, 4]) != want_opening:
        fail("merge opening: " + repr(merge_opening("alpha", 9, [3, 4])))
    failed = merge_failed(["alpha.2"], 1)
    if "The merge could not finish" not in failed:
        fail("merge failure is said")
    if "alpha.2" not in failed:
        fail("merge failure names the stopped work")
    if "queued again" not in failed:
        fail("merge failure says what was queued again")
    if "queued again" in merge_failed(["alpha.2", "alpha.5"], 0):
        fail("no give-back without dropped prompts")
    failed_close = close_all_failed(["alpha.2"], 2)
    if "The close-all could not finish" not in failed_close:
        fail("close-all failure is said")
    if "2 dropped prompts were queued again" not in failed_close:
        fail("close-all failure counts the give-back")
    if close_all_notice("alpha") != "Closed all sessions of alpha. This is a fresh session.":
        fail("close all notice")
