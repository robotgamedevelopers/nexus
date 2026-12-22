import json, copy, fnmatch, re, subprocess, sys
# Usage: python3 -I gen_cases.py <this directory> <a nexus checkout holding release v1.0.80 (6f6b54693)>
V1 = "6f6b54693"  # release v1.0.80; first recorded at main 01058c7a (v1.0.73)
out, repo = sys.argv[1], sys.argv[2]
src = subprocess.run(["git","-C",repo,"show",V1+":drivers/rpc/nexus_rpc/project_tools.py"],capture_output=True,text=True,check=True).stdout
# From SERVER_ALIAS (v1.0.80: nexus_project_<8 hex> is nexus's own server, 52c3cf58c) to the end of permission.
start = src.index("SERVER_ALIAS = "); end = src.index("def object_arguments")
ns = {"GROK_WORKER": "nexus-worker", "re": re}
exec(src[start:end], ns)
permission = ns["permission"]

OPTS = [{"optionId":"allow","name":"Allow","kind":"allow_once"},{"optionId":"deny","name":"Deny","kind":"reject_once"}]
def call(server="nexus_project", tool="project_shell", sid="sess-row02-a", raw_differs=False, name="call_mcp_tool", opts=OPTS):
    args = {"Arguments":{"command":"hostname"},"ServerName":server,"ToolName":tool}
    raw = copy.deepcopy(args)
    if raw_differs: raw["Arguments"] = {"command":"id"}
    tc = {"sessionUpdate":"tool_call","toolCallId":"tc-row02-0001","name":name,"args":args,"status":"pending",
          "kind":"execute","title":f"MCP Tool {tool}","rawInput":raw}
    return {"sessionId":sid,"toolCall":tc,"options":copy.deepcopy(opts)}

perm_cases = [
 ("served-tool-own-session", call(), "sess-row02-a", ["project_shell"]),
 ("renamed-second-server", call(server="nexus_project_49fd85b9"), "sess-row02-a", ["project_shell"]),
 ("other-server", call(server="some_other_server"), "sess-row02-a", ["project_shell"]),
 ("tool-not-served", call(tool="project_unserved"), "sess-row02-a", ["project_shell"]),
 ("other-session", call(sid="sess-row02-b"), "sess-row02-a", ["project_shell"]),
 ("no-session-yet", call(), "", ["project_shell"]),
 ("rawinput-differs-from-args", call(raw_differs=True), "sess-row02-a", ["project_shell"]),
 ("resume-direct-name", call(name="mcp_nexus_project_project_shell"), "sess-row02-a", ["project_shell"]),
 ("refused-without-reject-option", call(server="some_other_server", opts=[OPTS[0]]), "sess-row02-a", ["project_shell"]),
]
pc = []
for cid, params, session, tools in perm_cases:
    pc.append({"id":cid,"session":session,"tools":tools,"params":params,
               "expect":permission(params, session or None, set(tools))})

v1 = json.loads(open(out+"/settings.v1.json").read())["permissions"]
old = json.loads(open(out+"/settings.before-1773.json").read())["permissions"]
def verdict(rules, kind, target):
    m = lambda r: r.startswith(kind+"(") and r.endswith(")") and fnmatch.fnmatchcase(target, r[len(kind)+1:-1])
    if any(m(r) for r in rules.get("deny",[])): return "deny"
    if any(m(r) for r in rules.get("ask",[])): return "ask"
    return "default"
targets = [("mcp","nexus_project/project_shell"),("mcp","nexus_project/project_unserved"),
           ("mcp","nexus_project_49fd85b9/project_shell"),("mcp","some_other_server/anything"),
           ("read_file","/tmp/row02/example.txt"),("write_file","/tmp/row02/example.txt"),("command","hostname"),
           ("read_url","https://example.invalid/"),("execute_url","https://example.invalid/")]
rc = [{"kind":k,"target":t,"expect":verdict(v1,k,t),"before_1773":verdict(old,k,t)} for k,t in targets]
json.dump({"source":"release v1.0.80 (6f6b54693); PR #1773 (aaaca3caf), the alias 52c3cf58c","rule_cases":rc,"permission_cases":pc},
          open(out+"/cases.json","w"), indent=1, sort_keys=True)
for c in rc: print(c["kind"],c["target"],c["expect"],c["before_1773"])
for c in pc: print(c["id"], c["expect"])
