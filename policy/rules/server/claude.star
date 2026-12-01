# TRACER BULLET, NOT THE PRODUCT (src/driver/claude_stream.h): the Claude harness's table for the native driver
# (`nexus server claude-driver`), which drives the claude CLI over stream-json with no Node and no Agent SDK.
#
# The server's decide("claude_harness", context, config) answers how to start Claude and what to tell it first:
#   program      the claude program (config.json "claude_program", else `claude` on the PATH)
#   args         its arguments: the flags the Agent SDK 0.3.322 passes the Node driver's Claude (sdk.mjs
#                ProcessTransport.initialize, recorded on mini-m5: tests/driver/fixtures/claude-2.1.322-wire.txt),
#                then the session's own (--resume, --model, --effort)
#   initialize   the body of the first control request (subtype "initialize")
#   summary_keys the input fields a tool's one-line summary is taken from, first found (drivers/claude toolSummary)
#
# context: {"cwd": str, "resume": str, "model": str, "effort": str}; an empty string is absent.

_STREAM = [
    "--output-format", "stream-json",
    "--verbose",
    "--input-format", "stream-json",
]

# What the Node driver asks of Claude through the SDK's options (drivers/claude/src/main.ts): no settings files, every
# call allowed behind nexus's wall, permission prompts answered on the control channel, and text as it streams.
_HARNESS = [
    "--permission-prompt-tool=stdio",
    "--setting-sources=",
    "--permission-mode=bypassPermissions",
    "--allow-dangerously-skip-permissions",
    "--include-partial-messages",
]

_SUMMARY_KEYS = ["command", "file_path", "notebook_path", "path", "pattern", "url", "query", "description", "prompt"]

def claude_harness(context, config):
    args = list(_STREAM) + list(_HARNESS)
    for flag, key in [("--resume", "resume"), ("--model", "model"), ("--effort", "effort")]:
        value = context.get(key, "")
        if value:
            args += [flag, value]
    return {
        "program": config.get("claude_program", "claude"),
        "args": args,
        "initialize": {"subtype": "initialize"},
        "summary_keys": _SUMMARY_KEYS,
    }
