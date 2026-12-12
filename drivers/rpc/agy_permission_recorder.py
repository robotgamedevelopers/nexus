"""Record agy acp asking for an MCP call, against a scripted Gemini gateway (AGY_LLM_GATEWAY_URL, no Google login)
and a fake nexus_project MCP server: the fixtures antigravity-<version>-mcp-*.json. Run it on a bench, never with a
real login; its home, room and gateway are throwaway, and nothing it records names them.

usage: RPC=<drivers/rpc> [SETTINGS=<file>] [WATCH=<seconds>] python3 -I agy_permission_recorder.py <agy> <empty dir>
           <mode> <out.json>
mode: allow    answer each session/request_permission with its allow_once option
      silent   never answer one; wait WATCH seconds for the prompt to end, then cancel it
SETTINGS: the account settings.json to run with (default: antigravity_account._SETTINGS)
"""
import json, os, subprocess, sys, threading, time, http.server, socketserver
from pathlib import Path

AGY, WORK, MODE, OUT = sys.argv[1], Path(sys.argv[2]), sys.argv[3], Path(sys.argv[4])
WATCH = float(os.environ.get("WATCH", "600"))
RPC = Path(os.environ["RPC"])
sys.path.insert(0, str(RPC))
from nexus_rpc import antigravity_account as agy  # noqa: E402

log = open(WORK / "gateway.log", "a")
calls = {"n": 0}


def sse(obj):
    return ("data: " + json.dumps(obj) + "\r\n\r\n").encode()


def tool_names(body):
    names = []
    for t in body.get("tools", []) or body.get("request", {}).get("tools", []) or []:
        for f in t.get("functionDeclarations", []) or t.get("function_declarations", []) or []:
            names.append(f.get("name"))
    return names


class Gateway(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def do_GET(self):
        log.write(json.dumps({"GET": self.path}) + "\n"); log.flush()
        data = json.dumps({"models": []}).encode()
        self.send_response(200); self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data))); self.end_headers(); self.wfile.write(data)

    def do_POST(self):
        raw = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        try:
            body = json.loads(raw)
        except ValueError:
            body = {}
        req = body.get("request", body)
        names = tool_names(req)
        contents = req.get("contents", [])
        saw_result = any("functionResponse" in p or "function_response" in p
                         for c in contents for p in c.get("parts", []))
        log.write(json.dumps({"POST": self.path, "tools": names, "turns": len(contents), "result": saw_result,
                              "last": json.dumps(contents[-1])[:600] if contents else None}) + "\n"); log.flush()
        if "streamGenerateContent" not in self.path and "generateContent" not in self.path:
            parts = [{"text": "Recorder title"}]
        elif not saw_result and "call_mcp_tool" in names and calls["n"] == 0:
            calls["n"] += 1
            parts = [{"functionCall": {"name": "call_mcp_tool", "args": {
                "ServerName": "nexus_project", "ToolName": "project_shell", "Arguments": {"command": "hostname"}}}}]
        else:
            parts = [{"text": "Done."}]
        chunk = {"candidates": [{"content": {"role": "model", "parts": parts}, "finishReason": "STOP", "index": 0}],
                 "usageMetadata": {"promptTokenCount": 10, "candidatesTokenCount": 5, "totalTokenCount": 15},
                 "modelVersion": "recorder"}
        if "alt=sse" in self.path or "stream" in self.path.lower():
            data = sse(chunk if "request" not in body else {"response": chunk})
            self.send_response(200); self.send_header("Content-Type", "text/event-stream")
        else:
            data = json.dumps(chunk if "request" not in body else {"response": chunk}).encode()
            self.send_response(200); self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data))); self.end_headers(); self.wfile.write(data)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


MCP = r'''
import json, sys
for line in sys.stdin:
    m = json.loads(line)
    if "id" not in m:
        continue
    meth = m.get("method")
    if meth == "initialize":
        r = {"protocolVersion": m["params"].get("protocolVersion", "2025-06-18"), "capabilities": {"tools": {}},
             "serverInfo": {"name": "nexus_project", "version": "1"}}
    elif meth == "tools/list":
        r = {"tools": [{"name": "project_shell", "description": "Run a shell command in the project.",
                        "inputSchema": {"type": "object", "properties": {"command": {"type": "string"}},
                                        "required": ["command"]}}]}
    elif meth == "tools/call":
        r = {"content": [{"type": "text", "text": "recorder-host"}]}
    else:
        r = {}
    sys.stdout.write(json.dumps({"jsonrpc": "2.0", "id": m["id"], "result": r}) + "\n"); sys.stdout.flush()
'''


def main():
    home = WORK / "home"
    room = home / "room" / "project-recorder"
    room.mkdir(parents=True, exist_ok=True)
    os.chmod(home, 0o700)
    (WORK / "mcp_server.py").write_text(MCP)
    spec = {"command": sys.executable, "args": ["-I", str(WORK / "mcp_server.py")]}
    agy.write_project_agents(room / ".agents", None)
    data = home / ".gemini" / "antigravity-cli"
    data.mkdir(parents=True, exist_ok=True)
    settings = Path(os.environ["SETTINGS"]).read_text() if os.environ.get("SETTINGS") else agy._SETTINGS
    (data / "settings.json").write_text(settings)
    gw = Server(("127.0.0.1", 0), Gateway)
    threading.Thread(target=gw.serve_forever, daemon=True).start()
    env = {"HOME": str(home), "PATH": "/usr/bin:/bin", "LANG": "C.UTF-8", "TMPDIR": str(WORK / "tmp"),
           "AGY_LLM_GATEWAY_URL": f"http://127.0.0.1:{gw.server_address[1]}",
           "AGY_LLM_GATEWAY_API_KEY": "recorder-fixture-key"}
    for k in ("AGY_LLM_GATEWAY_WIRE_PROTOCOL",):
        if k in os.environ:
            env[k] = os.environ[k]
    (WORK / "tmp").mkdir(exist_ok=True)
    cmd = [AGY, "acp", "--disable-telemetry", "--gemini-dir", str(home / ".gemini"), "--cli_dir_name=.",
           "--agent", "nexus-project", "--sandbox"]
    p = subprocess.Popen(cmd, cwd=room, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=open(WORK / "agy.stderr", "w"), text=True)
    recorded, answers, lock = [], {}, threading.Lock()
    t0 = time.monotonic()
    timeline = []

    def send(obj):
        p.stdin.write(json.dumps(obj) + "\n"); p.stdin.flush()

    def reader():
        for line in p.stdout:
            try:
                m = json.loads(line)
            except ValueError:
                continue
            at = round(time.monotonic() - t0, 1)
            with lock:
                if "method" in m:
                    recorded.append([m["method"], m.get("params"), *([str(m["id"])] if "id" in m else [])])
                    timeline.append([at, m["method"], (m.get("params") or {}).get("update", {}).get("sessionUpdate"),
                                     (m.get("params") or {}).get("update", {}).get("status")])
                    if m["method"] == "session/request_permission" and MODE == "allow":
                        opt = next(o["optionId"] for o in m["params"]["options"] if o["kind"] == "allow_once")
                        send({"jsonrpc": "2.0", "id": m["id"], "result": {"outcome": {"outcome": "selected",
                                                                                        "optionId": opt}}})
                    elif "id" in m and m["method"] != "session/request_permission":
                        send({"jsonrpc": "2.0", "id": m["id"], "error": {"code": -32601, "message": "not here"}})
                else:
                    answers[str(m.get("id"))] = m
                    timeline.append([at, "answer", str(m.get("id")), list(m)[1:]])

    threading.Thread(target=reader, daemon=True).start()

    def call(i, method, params, wait=60):
        send({"jsonrpc": "2.0", "id": i, "method": method, "params": params})
        end = time.monotonic() + wait
        while time.monotonic() < end:
            if str(i) in answers:
                return answers[str(i)]
            time.sleep(0.05)
        return None

    print("init", json.dumps(call(0, "initialize", {"protocolVersion": 1, "clientCapabilities": {}}))[:300])
    new = call(1, "session/new", {"cwd": str(room), "mcpServers": [{"name": "nexus_project", **spec, "env": []}],
                                  "_meta": {"antigravity": {"systemPrompt": {"append": "Recorder."}}}})
    print("new", json.dumps(new)[:400])
    sid = new["result"]["sessionId"]
    prompt = call(2, "session/prompt", {"sessionId": sid, "prompt": [{"type": "text", "text": "Run hostname."}]},
                  wait=WATCH)
    print("prompt", json.dumps(prompt)[:400])
    if MODE == "silent" and prompt is None:
        print("cancel after", WATCH)
        send({"jsonrpc": "2.0", "method": "session/cancel", "params": {"sessionId": sid}})
        time.sleep(15)
    p.terminate()
    try:
        p.wait(10)
    except subprocess.TimeoutExpired:
        p.kill()
    with lock:
        version = subprocess.run([AGY, "--version"], capture_output=True, text=True, env=env).stdout.strip()
        OUT.write_text(json.dumps({"source": f"agy {version} acp --agent nexus-project, drivers/rpc/agy_permission_recorder.py"
                                             f" {MODE}", "settings": json.loads(settings), "session": sid,
                                   "messages": recorded, "timeline": timeline, "prompt_answer": prompt},
                                  indent=2) + "\n")
    print("recorded", len(recorded))


main()
