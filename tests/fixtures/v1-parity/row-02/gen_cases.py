import json, copy, fnmatch, re, subprocess, sys
# Usage: python3 -I gen_cases.py <this directory> <a nexus checkout holding tag v1.0.80>
# The permission answers are v1.0.80's own project_tools.permission, with the module names it reads taken from the
# same release: SERVER_ALIAS (project_tools.py), grok_account.worker_effort (its WORKER and _WORKER_TYPE), and
# worker_types.DEFAULT_EFFORT.
out, repo = sys.argv[1], sys.argv[2]
REF = "v1.0.80"
def show(path):
    return subprocess.run(["git","-C",repo,"show",f"{REF}:{path}"],capture_output=True,text=True,check=True).stdout
src = show("drivers/rpc/nexus_rpc/project_tools.py")
grok = show("drivers/rpc/nexus_rpc/grok_account.py")
kinds = show("drivers/rpc/nexus_rpc/worker_types.py")
def line(text, prefix):
    (found,) = [l for l in text.splitlines() if l.startswith(prefix)]
    return found
ns = {"re": re}
exec(line(kinds, "DEFAULT_EFFORT = "), ns)
exec(line(grok, "WORKER = "), ns)
exec(line(grok, "_WORKER_TYPE = "), ns)
exec(grok[grok.index("def worker_effort(type_name):"):grok.index("def worker_efforts")], ns)
ns["grok_worker_effort"] = ns["worker_effort"]
exec(line(src, "SERVER_ALIAS = "), ns)
start = src.index("def permission(params, session, tools):"); end = src.index("def object_arguments")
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
 ("refused-without-reject-option", call(server="nexus_project_49fd85b9", opts=[OPTS[0]]), "sess-row02-a", ["project_shell"]),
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
json.dump({"source":"v1.0.80 (permission_cases); main 01058c7a, PR #1773 (aaaca3caf) (rule_cases)",
           "rule_cases":rc,"permission_cases":pc},
          open(out+"/cases.json","w"), indent=1, sort_keys=True)
for c in rc: print(c["kind"],c["target"],c["expect"],c["before_1773"])
for c in pc: print(c["id"], c["expect"])
