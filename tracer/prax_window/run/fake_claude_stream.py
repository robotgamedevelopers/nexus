#!/usr/bin/env python3
"""The Prax window tracer's streaming stand-in for the Claude CLI (THROWAWAY).

app/tests/desktop_dual_claude_fixture.py, the fixture v2's desktop tests run, answers one fixed prompt with its whole
reply at once. The tracer also has to watch a reply grow, so this is that fixture with two changes: it answers any
prompt, any number of times, and it streams its reply as content_block_delta events over a few seconds before the
complete assistant message. It keeps the fixture's check that it runs in the account's own isolated home. No network,
no provider, no sign-in.
"""

import argparse
import json
import os
from pathlib import Path
import sys
import time


SESSION_ID = "5dddc49a-57ae-4427-8d37-673db56f4129"

REPLY = """# A streamed reply

This text comes from the tracer's stand-in vendor CLI, through v2's driver, store and sync, and is drawn by **v1's
transcript** in v2's application window process. *Nothing here reached a provider.*

- a list item with `inline code` and a [link](https://example.com)
- emoji: 🚀 🌍 ✅ 🎉 👩‍💻 🇨🇦
- CJK: 日本語のテキスト、中文文本，한국어 텍스트
- accents and symbols: café, naïve, Ελληνικά, Кириллица, → ≤ ∑ π

```cpp
// a fenced code block
int main() { return 0; }
```

| phase  | what it is                         |
|--------|------------------------------------|
| layout | the rounds: v1's build, Prax's layout |
| render | the CPU renderer, into the IOSurface |

1. first numbered item
2. second numbered item, long enough that it has to wrap onto a second line at the window's width, to show the wrap

> a block quote, to end with.
"""


def emit(**message):
    print(json.dumps(message), flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--print", action="store_true")
    parser.add_argument("--verbose", action="store_true")
    parser.add_argument("--input-format")
    parser.add_argument("--output-format")
    parser.add_argument("--resume")
    parser.add_argument("--model")
    args, _ = parser.parse_known_args()

    cwd = Path.cwd()
    expected_home = cwd.parent.parent / "accounts" / "claude-fixture"
    if (Path(os.environ["HOME"]).resolve() != expected_home.resolve() or
            Path(os.environ["CLAUDE_CONFIG_DIR"]).resolve() != (expected_home / ".claude").resolve()):
        parser.error("the stand-in requires the isolated Claude account home")

    chunk = int(os.environ.get("TRACER_FAKE_CHUNK", "24"))
    pause = float(os.environ.get("TRACER_FAKE_PAUSE", "0.12"))
    initialized = False
    turn = 0
    for line in sys.stdin:
        request = json.loads(line)
        if request.get("type") == "control_request":
            if request["request"]["subtype"] == "initialize" and not initialized:
                initialized = True
                emit(type="control_response", response={
                    "subtype": "success", "request_id": request["request_id"], "response": {},
                })
                emit(type="system", subtype="init", session_id=SESSION_ID)
            else:
                emit(type="control_response", response={
                    "subtype": "success", "request_id": request.get("request_id"), "response": {},
                })
            continue
        if request.get("type") != "user":
            continue
        turn += 1
        message_id = f"tracer-stream-{turn}"
        emit(type="stream_event", parent_tool_use_id=None, session_id=SESSION_ID,
             event={"type": "message_start", "message": {"id": message_id}})
        for at in range(0, len(REPLY), chunk):
            emit(type="stream_event", parent_tool_use_id=None, session_id=SESSION_ID,
                 event={"type": "content_block_delta", "index": 0,
                        "delta": {"type": "text_delta", "text": REPLY[at:at + chunk]}})
            time.sleep(pause)
        emit(type="assistant", parent_tool_use_id=None, session_id=SESSION_ID, message={
            "id": message_id, "content": [{"type": "text", "text": REPLY}],
        })
        emit(type="result", subtype="success", is_error=False, result=REPLY, session_id=SESSION_ID)


if __name__ == "__main__":
    main()
