# Every Nexus slash command: where it is answered, and whether it needs the model (docs/policy.md, "The command table").
# Glenn, 2026-11-30: "while i was stuck in out of credits, /info didn't work" and "you should think about all the slash
# commands and which ones MUST wowrk even when out of credits."; of the ones that need the model, "I'd prefer if you just
# queue these up or discard them. I don't need chatty responses."
#
# A command Nexus itself answers, or one that changes the conversation's own settings, runs in every state (out of
# credits, signed out, mid-turn) and is never sent to the AI as a prompt: client/window.star uses these names for prompt_command, which
# keeps the account reminder's Enter and the window's sign-in off them. Only a command that needs the model to do work
# may wait, with no notice: it goes as a prompt does. None of Nexus's own does. A line starting with "/" that is not here
# goes to the AI as any prompt does, with no notice.
#
# Each row: (where it is answered, whether it needs the model). "window" means client/window.star and
# src/view.cpp promptKey. "server" means
# server/conversation.star's _command, applied by Hub::applyMessage, which marks each answer so hide mode shows it. The
# window sends a server command up as the person's text, and the server answers it and never hands it to a driver
# (sync_unit every_command_answered_out_of_credits_and_signed_out answers each server row; both hosts load this
# module in their own policy bundle).
COMMANDS = {
    # Where the person stands.
    "/help": ("window", False),
    "/info": ("server", False),
    "/update": ("server", False),
    "/usage": ("server", False),
    "/agents": ("server", False),
    # The way out: another account (signed in, or signed in to first: /account), a sign-out.
    "/account": ("window", False),
    "/logout": ("window", False),
    # The conversation's own settings. /model and /effort alone open the window's picker, whose choice the server sets.
    # /goal <text> stores the goal (a setting), and its text then goes as the person's own prompt, as any prompt does.
    # /compact only marks the next turn to start from Nexus's own transcript handoff (compact_context): it asks the
    # model for nothing. /clear signed out clears the window's own copy (clear_local).
    "/model": ("server", False),
    "/effort": ("server", False),
    "/goal": ("server", False),
    # /name <words> names the session in its AI's list; /name clear clears the name; /name alone answers with the name
    # (the server keeps it: SessionInfo name).
    "/name": ("server", False),
    "/compact": ("server", False),
    # /merge: the window shows the merged session once the server makes it, and the server does the rest (docs/merge.md).
    "/merge": ("window", False),
    "/clear": ("server", False),
    "/quiet": ("window", False),
    "/loud": ("window", False),
    "/secrets": ("window", False),
    # Control of the session and the window.
    "/stop": ("window", False),
    # /load opens the Load modal of the AI's archived sessions, as Command-L does (the same window command).
    "/load": ("window", False),
    # /new [name] makes a new session of the tab's AI, as Command-N does, and names it as /name does; /terminal opens a
    # terminal tab, as Command-T does (the same window commands).
    "/new": ("window", False),
    "/terminal": ("window", False),
    "/close": ("window", False),
    "/restart": ("window", False),
    "/quit": ("window", False),
}

def _model_parts(name):
    for sep in [".", "_", "/", ":"]:
        name = name.replace(sep, "-")
    return name.lower().split("-")

def family_model(name, choices, resolved):
    if name in choices:
        return name
    # The full id a choice resolves to selects that choice: Claude lists Fable as "claude-fable-5-2[1m]", its
    # 1M-context variant, resolving to "claude-fable-5-2", and `/model claude-fable-5-2` means it.
    for candidate in choices:
        if resolved.get(candidate) == name:
            return candidate
    best = None
    latest = []
    for candidate in choices:
        parts = _model_parts(resolved.get(candidate) or candidate)
        if name.lower() not in parts:
            continue
        version = [int(part) for part in parts if part and part.isdigit()]
        if best == None or version > latest:
            best = candidate
            latest = version
    return best
