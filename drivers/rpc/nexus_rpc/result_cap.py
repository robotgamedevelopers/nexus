"""The size guard on every nexus_* tool's result, for the RPC drivers (drivers/claude/src/result-cap.ts is its twin for
Claude; both hold the same cap and the same notice, and each driver's unit tests pin them).

Why 64 KiB: a harness writes an MCP result larger than its limit (Claude Code's MAX_MCP_OUTPUT_TOKENS, 25,000 tokens
by default) to a file and gives the AI only the file's name, so the AI pays a second read for what it asked. 64 KiB of
the text these tools return (English, JSON, tables; about 3 to 4 bytes a token) is about 16,000 to 22,000 tokens: under
that limit with room for the notice. A result past it is a listing the verb can narrow, so the notice says how."""

# The most UTF-8 bytes of text any nexus_* tool returns, the notice included.
CAP = 64 * 1024

# How to get the rest from a tool whose help shows narrowing arguments, by tool; others get GENERAL_HINT.
NARROWING_HINTS = {
    "nexus_sprint": "Name one record: action show with args [<name>]; for the queue, action queue with args [\"--state\", "
                    "<state>] or [\"--json\"] (nova-sprint help show, help queue).",
    "nexus_registry": "Read one record: args [<kind>, \"show\", <name>]; history takes --max <n> (nova-config help).",
    "nexus_config": "Read one record: action \"<kind> show\" with name; history takes limit and since.",
}
GENERAL_HINT = "Ask for less: name one record, or use the verb's own filter or paging arguments (its help lists them)."


def notice(tool, full_bytes):
    """The notice that ends a truncated result."""
    return (f"\n\n[Result truncated: the full result is {full_bytes} bytes; only its start is shown, {CAP // 1024} KiB "
            f"with this note. {NARROWING_HINTS.get(tool, GENERAL_HINT)}]")


def utf8_prefix(text, size):
    """The longest prefix of `text` that is at most `size` UTF-8 bytes, cut between characters, never inside one."""
    data = text.encode("utf-8", errors="surrogatepass")
    if len(data) <= size:
        return text
    cut = max(0, size)
    while cut > 0 and data[cut] & 0xC0 == 0x80:  # data[cut] is a continuation byte: back to its character's lead byte
        cut -= 1
    return data[:cut].decode("utf-8", errors="surrogatepass")


def _size(text):
    return len(text.encode("utf-8", errors="surrogatepass"))


def cap(tool, result):
    """`result` with its text held to CAP in all: the same object when it fits; otherwise the text up to the cap, less
    the notice, and the notice saying it was cut, the full size and how to get the rest. Other parts are kept."""
    if not isinstance(result, dict) or not isinstance(result.get("content"), list):
        return result
    parts = result["content"]
    is_text = [isinstance(p, dict) and p.get("type") == "text" and isinstance(p.get("text"), str) for p in parts]
    full = sum(_size(p["text"]) for p, t in zip(parts, is_text) if t)
    if full <= CAP:
        return result
    end = notice(tool, full)
    room = CAP - _size(end)
    content, noticed = [], False
    for part, text in zip(parts, is_text):
        if not text:
            content.append(part)
        elif noticed:
            continue
        elif _size(part["text"]) <= room:
            content.append(part)
            room -= _size(part["text"])
        else:
            content.append({**part, "text": utf8_prefix(part["text"], room) + end})
            noticed = True
    return {**result, "content": content}
