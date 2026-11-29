"""Call a helper shipped with the running server build."""
import json
import subprocess


def call(helper, arguments, *context):
    body = json.dumps(arguments, ensure_ascii=False, separators=(",", ":")).encode()
    if len(body) > 1024 * 1024:
        return {"isError": True, "content": [{"type": "text", "text": "Tool request exceeds 1 MiB"}]}
    timeout=10815 if str(helper).endswith("/nexus-reserve") and arguments.get("action") in ("run","sandbox") else 15
    proc = subprocess.run([helper, "mcp-call", *context], input=body, env={}, capture_output=True, timeout=timeout)
    result = proc.stderr.decode().strip() if proc.returncode else proc.stdout.decode()
    return {"isError": bool(proc.returncode), "content": [{"type": "text", "text": result}]}
