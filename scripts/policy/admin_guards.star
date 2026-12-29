"""The words of the admin AI's two shell guards (app/guards): what the AI reads when nexus refuses its command.

The guards decide in C++ (app/guards/ssh_identity.cpp, app/guards/nexus_kill.cpp) and hand their reasons here as codes
with values; every sentence is v1.0.80's (drivers/claude/src/ssh-identity.ts and nexus-kill.ts), word for word.
"""

# Where the server's own allow list of keys lives, as the refusal names it (the server passes its own: the file is
# ssh-identities.json in its state directory, as v1's is in ~/.nexus/server).
ALLOW_FILE = "~/.nexus/server/ssh-identities.json"

# The compliant ssh a refusal shows.
EXAMPLE = "`ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes …`"

# How far a refused command is shown, in characters, before it is cut.
SHOWN_MAX = 200

# How many of nexus's own processes a kill refusal names, and how much of each command line.
HITS_SHOWN = 3
HIT_ARGS_MAX = 80

# Why nexus could not check a call, by code. {file} is the allow list's file.
CAUSES = {
    "allow_list_shape": "{file} is not {{\"allow\": [paths under ~/.ssh]}}",
    "allow_list_read": "{file} does not read",
    "process_table": "the process table does not read",
    "judge_failed": "its check failed",
    "timeout": "its check took longer than nexus waits",
    "cancelled": "its check was cancelled",
    "stopped": "the AI was stopped while it was checked",
    "unjudged": "nexus is not running its check",
}

def _where(code):
    if code == "ssh":
        return "it reaches its repository over ssh"
    return "it reaches a remote by name, whose URL (and so ssh and ~/.ssh/config) the command does not show"

def _step_words(step, rest, inner):
    """One reason's words. `rest` is the words of the reason it leads to, `inner` a ProxyCommand's whole refusal."""
    code = step.get("code", "")
    if code == "agent_flag":
        return "it forwards the agent (-A): the agent holds the person's keys"
    if code == "agent_option":
        return "it forwards the agent (ForwardAgent " + step.get("value", "") + "): the agent holds the person's keys"
    if code == "jump_flag":
        return "it jumps through another host (-J), whose ssh offers keys this command does not name"
    if code == "jump_option":
        return "it jumps through another host (ProxyJump), whose ssh offers keys this command does not name"
    if code == "program_flag":
        return "it runs " + step.get("program", "") + " in place of ssh (-S), whose keys cannot be proven"
    if code == "proxy_command":
        return "its ProxyCommand: " + (inner or "")
    if code == "reads_ssh_config":
        return "it reads ~/.ssh/config (no -F /dev/null), whose IdentityFile lines name the person's keys beside any -i"
    if code == "reads_config":
        return "it reads the config file " + step.get("file", "") + ", not -F /dev/null"
    if code == "no_key":
        return "it names no key (-i), so ssh offers its defaults, the person's ~/.ssh/id_*"
    if code == "key_variable":
        return "its key " + step.get("key", "") + " is a variable the command does not set, so which key it offers cannot be proven"
    if code == "key_person":
        return step.get("key", "") + " is one of the person's own keys (id_*)"
    if code == "key_not_allowed":
        return step.get("key", "") + " is a key under ~/.ssh that is not on the allow list"
    if code == "no_identities_only":
        return "it has no -o IdentitiesOnly=yes, so ssh offers the agent's keys and its defaults (~/.ssh/id_*) beside -i"
    if code == "text_unset":
        return "its " + step.get("what", "") + " (" + step.get("text", "") + ") names " + step.get("names", "") + ", which the command does not set"
    if code == "text_not_ssh":
        return "its " + step.get("what", "") + " (" + step.get("text", "") + ") is not ssh, so its keys cannot be proven"
    if code == "text":
        return "its " + step.get("what", "") + ": " + (rest or "")
    if code == "git_ssh_program":
        return _where(step.get("where", "")) + ", through GIT_SSH " + step.get("value", "") + ", whose keys cannot be proven"
    if code == "git_no_command":
        return _where(step.get("where", "")) + " with no GIT_SSH_COMMAND or core.sshCommand, so git's ssh offers ~/.ssh/config's keys and the person's ~/.ssh/id_*"
    if code == "git_and":
        return _where(step.get("where", "")) + ", and " + (rest or "")
    if code == "rsync_default":
        return "it copies to or from a host over rsync's default ssh, with no -e naming its key"
    if code == "program_unset":
        return ("its program " + step.get("program", "") + " is a variable the command does not set, so its ssh argv and the " +
                "key it offers cannot be proven; spell the ssh out, or set the variable in the same command")
    if code == "too_deep":
        # v2's own words: v1 reached the same end when JavaScript ran out of stack ("could not check this call").
        return "it nests commands deeper than nexus reads, so the key its ssh offers cannot be proven"
    if code == "argument_unset":
        return ("its argument " + step.get("argument", "") + " is a variable the command does not set, which could carry " +
                "another key, config or host, so the key it offers cannot be proven")

    # A code these words do not know yet still refuses: it is named as it is.
    return code

def _shown(words):
    shown = " ".join(words)
    if len(shown) > SHOWN_MAX:
        return shown[:SHOWN_MAX] + "…"
    return shown

def _ssh_refusal(words, why, allow, allow_file):
    return ("nexus refuses `" + _shown(words) + "`: " + why + ". The rule: an AI never offers the person's own SSH keys " +
            "(~/.ssh/id_* and any key under ~/.ssh not on nexus's allow list), so every ssh, scp, sftp, rsync over ssh and " +
            "git over ssh names its config, its key and nothing else: " + EXAMPLE + " (git: `GIT_SSH_COMMAND=\"ssh -F " +
            "/dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes\" git fetch git@host:org/repo.git` or `git -c " +
            "core.sshCommand=\"…\" …`, with the URL itself, not a ~/.ssh/config alias; rsync: `rsync -e \"ssh -F " +
            "/dev/null -i … -o IdentitiesOnly=yes\" …`). No -A or ForwardAgent. Keys allowed under ~/.ssh: " +
            ", ".join(allow) + " (" + allow_file + ").")

def ssh_identity_words(refusal, allow_file = ALLOW_FILE):
    """The sentence for app/guards ssh_identity_refusal(): {"frames": [{"shown", "chain"}], "allow": [...]}.

    Each frame after the first is the whole refusal of the ProxyCommand its predecessor's chain ends in.
    """
    allow = refusal.get("allow", [])
    text = None
    for frame in reversed(refusal.get("frames", [])):
        why = None
        for step in reversed(frame.get("chain", [])):
            why = _step_words(step, why, text)
        text = _ssh_refusal(frame.get("shown", []), why or "", allow, allow_file)
    return text or ""

def kill_words(refusal):
    """The sentence for app/guards nexus_kill_refusal(): {"shown": [...], "count", "hits": [{"pid", "args"}]}: how many
    there are, and the first of them."""
    if refusal.get("too_deep", False):
        # v2's own words: v1 reached the same end when JavaScript ran out of stack ("could not check this call").
        return ("nexus refuses `" + _shown(refusal.get("shown", [])) + "`: it nests commands deeper than nexus reads, " +
                "so whether it ends nexus's own processes cannot be proven.")
    hits = refusal.get("hits", [])
    named = []
    for hit in hits[:HITS_SHOWN]:
        named.append(str(hit.get("pid", "")) + " (" + hit.get("args", "")[:HIT_ARGS_MAX] + ")")
    return ("nexus refuses `" + " ".join(refusal.get("shown", [])) + "`: it would also end " + str(refusal.get("count", len(hits))) +
            " of nexus's own processes (the server, an AI's driver or what it runs), among them " + ", ".join(named) +
            ". A pattern matches every process whose name or command line has it, and drivers carry hosts, paths and " +
            "accounts on theirs. List yours first with `pgrep -fl <pattern>` and kill those pids, or narrow the pattern " +
            "until it matches only your own.")

def later_work_words(tool):
    """Work a stop could not clear (v1.0.80 drivers/claude/src/later-work.ts), and what to use instead."""
    instead = ("Use a session cron (CronCreate with durable false, which ends with this session) or nexus's own timers " +
               "(nexus_bus_send to yourself with at, in or every), which the person's stop cancels.")
    if tool == "CronCreate":
        return ("nexus refuses durable crons: the person's stop must clear every task and timer an AI set, and a durable " +
                "cron outlives the session and comes back in the next one. " + instead)
    return ("nexus refuses remote triggers: they run outside this machine, where the person's stop cannot reach them. " +
            instead)

def unchecked_words(cause, allow_file = ALLOW_FILE):
    """A call nexus could not judge is refused, never let through: why, by code (CAUSES) or as given."""
    why = CAUSES[cause].format(file = allow_file) if cause in CAUSES else cause
    return "nexus could not check this call (" + why + "), so it is refused"

def _expect(got, want):
    if got != want:
        fail("admin_guards words:\n got: " + got + "\nwant: " + want)

def test_admin_guards_words():
    allow = ["rowan-pq", "rowan"]
    tail = (". The rule: an AI never offers the person's own SSH keys (~/.ssh/id_* and any key under ~/.ssh not on nexus's " +
            "allow list), so every ssh, scp, sftp, rsync over ssh and git over ssh names its config, its key and nothing " +
            "else: `ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes …` (git: `GIT_SSH_COMMAND=\"ssh -F /dev/null " +
            "-i ~/.ssh/rowan-pq -o IdentitiesOnly=yes\" git fetch git@host:org/repo.git` or `git -c core.sshCommand=\"…\" " +
            "…`, with the URL itself, not a ~/.ssh/config alias; rsync: `rsync -e \"ssh -F /dev/null -i … -o " +
            "IdentitiesOnly=yes\" …`). No -A or ForwardAgent. Keys allowed under ~/.ssh: rowan-pq, rowan " +
            "(~/.nexus/server/ssh-identities.json).")
    _expect(ssh_identity_words({"frames": [{"shown": ["ssh", "-v", "-F", "/dev/null", "root@h"], "chain": [{"code": "no_key"}]}], "allow": allow}),
            "nexus refuses `ssh -v -F /dev/null root@h`: it names no key (-i), so ssh offers its defaults, the person's ~/.ssh/id_*" + tail)

    # A chain reads outermost first: git, then its GIT_SSH_COMMAND, then that ssh's own reason.
    chain = [{"code": "git_and", "where": "ssh"}, {"code": "text", "what": "GIT_SSH_COMMAND"}, {"code": "reads_ssh_config"}]
    _expect(ssh_identity_words({"frames": [{"shown": ["git", "push"], "chain": chain}], "allow": allow}),
            "nexus refuses `git push`: it reaches its repository over ssh, and its GIT_SSH_COMMAND: it reads ~/.ssh/config " +
            "(no -F /dev/null), whose IdentityFile lines name the person's keys beside any -i" + tail)

    # A ProxyCommand's refusal is whole inside its ssh's.
    inner = "nexus refuses `ssh j`: it has no -o IdentitiesOnly=yes, so ssh offers the agent's keys and its defaults (~/.ssh/id_*) beside -i" + tail
    _expect(ssh_identity_words({"frames": [
        {"shown": ["ssh", "h"], "chain": [{"code": "proxy_command"}]},
        {"shown": ["ssh", "j"], "chain": [{"code": "no_identities_only"}]},
    ], "allow": allow}), "nexus refuses `ssh h`: its ProxyCommand: " + inner + tail)

    # A long command is cut at 200 characters.
    cut = ["x" * 300]
    if not ssh_identity_words({"frames": [{"shown": cut, "chain": [{"code": "rsync_default"}]}], "allow": allow}).startswith("nexus refuses `" + "x" * 200 + "…`: "):
        fail("a long command is cut at 200 characters")

    _expect(kill_words({"shown": ["pkill", "-f", "h"], "hits": [
        {"pid": 1, "args": "a" * 100},
        {"pid": 2, "args": "b"},
        {"pid": 3, "args": "c"},
        {"pid": 4, "args": "d"},
    ]}), "nexus refuses `pkill -f h`: it would also end 4 of nexus's own processes (the server, an AI's driver or what it " +
         "runs), among them 1 (" + "a" * 80 + "), 2 (b), 3 (c). A pattern matches every process whose name or command line " +
         "has it, and drivers carry hosts, paths and accounts on theirs. List yours first with `pgrep -fl <pattern>` and " +
         "kill those pids, or narrow the pattern until it matches only your own.")

    _expect(kill_words({"too_deep": True, "shown": ["echo x"], "hits": []}),
            "nexus refuses `echo x`: it nests commands deeper than nexus reads, so whether it ends nexus's own " +
            "processes cannot be proven.")
    _expect(later_work_words("RemoteTrigger"), "nexus refuses remote triggers: they run outside this machine, where the " +
            "person's stop cannot reach them. Use a session cron (CronCreate with durable false, which ends with this " +
            "session) or nexus's own timers (nexus_bus_send to yourself with at, in or every), which the person's stop cancels.")
    if not later_work_words("CronCreate").startswith("nexus refuses durable crons: the person's stop must clear every task"):
        fail("a durable cron is refused as one")
    _expect(unchecked_words("allow_list_shape"),
            "nexus could not check this call (~/.nexus/server/ssh-identities.json is not {\"allow\": [paths under ~/.ssh]}), so it is refused")
    _expect(unchecked_words("allow_list_read", "/srv/n/ssh-identities.json"),
            "nexus could not check this call (/srv/n/ssh-identities.json does not read), so it is refused")
    _expect(unchecked_words("something new"), "nexus could not check this call (something new), so it is refused")
    for cause in CAUSES:
        if "{" in unchecked_words(cause).replace("{\"allow\"", ""):
            fail("a cause's words keep a placeholder: " + cause)
    if not ssh_identity_words({"frames": [{"shown": ["ssh", "h"], "chain": [{"code": "no_key"}]}], "allow": allow}, "/srv/n/x.json").endswith("rowan-pq, rowan (/srv/n/x.json)."):
        fail("the allow list's file is the one the server names")
