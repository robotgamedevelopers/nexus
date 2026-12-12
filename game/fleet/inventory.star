"""Game Layer S5: Ansible Dynamic Inventory & Target Host Digests (inventory.go parity)."""

load("records.star", "err", "ok_res", "parse_admin_runners")

SERVICE_LOG_DIR = "~/.local/state/nova/services"

def _unsafe(text):
    return {"__ansible_unsafe": str(text)}

def _has_template(val):
    s = str(val)
    return "{{" in s or "{%" in s or "{#" in s

def build_inventory(machines, services, local_host = ""):
    by_machine = {}
    for svc in services:
        mname = svc["machine"]
        if _has_template(svc.get("name", "")) or _has_template(svc.get("seat", "")) or _has_template(svc.get("log", "")):
            return err("corrupt_service", "service " + str(svc.get("name", "")) + " contains unsafe template markers", "fix service fields")
        for sk in svc.get("keys", []):
            if _has_template(sk):
                return err("corrupt_service", "service " + svc["name"] + " keys contains template markers", "fix service keys")
        uargv = []
        for a in svc.get("argv", []):
            if _has_template(a):
                return err("corrupt_service", "service " + svc["name"] + " argv contains template markers", "fix service argv")
            uargv.append(_unsafe(a))
        uenv = {}
        raw_env = svc.get("env", {})
        for ek in sorted(raw_env.keys()):
            if _has_template(ek) or _has_template(raw_env[ek]):
                return err("corrupt_service", "service " + svc["name"] + " env contains template markers", "fix service env")
            uenv[ek] = _unsafe(raw_env[ek])
        log_path = svc.get("log", "") or (SERVICE_LOG_DIR + "/" + svc["name"] + ".log")
        item = {
            "name": svc["name"],
            "argv": uargv,
            "seat": svc.get("seat", ""),
            "keys": svc.get("keys", []),
            "every": int(svc.get("every", 0)),
            "keepalive": bool(svc.get("keepalive", False)),
            "enabled": bool(svc.get("enabled", True)),
            "env": uenv,
            "log": _unsafe(log_path),
        }
        if mname not in by_machine:
            by_machine[mname] = []
        by_machine[mname].append(item)

    hostvars = {}
    groups = {"all": [], "bench": [], "runner": [], "services": [], "windows": []}
    seen_admin_fleet = {}

    for m in sorted(machines, key = lambda r: r["name"]):
        name = m["name"]
        if _has_template(name):
            return err("corrupt_machine", "machine name contains unsafe template", "fix machine name")
        for k in ["address", "user", "os", "arch", "public", "runner_scopes", "windows_runners", "windows_admin_runners"]:
            if _has_template(m.get(k, "")):
                return err("corrupt_machine", "machine " + name + ": unsafe template in " + k, "fix machine row")
        for rk, rv in m.get("runner_env", {}).items():
            if _has_template(rk) or _has_template(rv):
                return err("corrupt_machine", "machine " + name + ": unsafe template in runner_env", "fix machine runner_env")
        admins, aerr = parse_admin_runners(m.get("windows_admin_runners", ""))
        if admins == None:
            return err("corrupt_machine", "machine " + name + ": " + aerr, "fix windows_admin_runners")
        for a in admins:
            low = a["account"].lower()
            if low in seen_admin_fleet:
                return err("admin_clash", "admin runner " + a["account"] + " clashes with " + seen_admin_fleet[low], "deduplicate admin runners")
            seen_admin_fleet[low] = name

        groups["all"].append(name)
        runners = int(m.get("runners", 0))
        hv = {
            "ansible_host": m.get("address", "") or name,
            "ansible_user": m.get("user", ""),
            "runners": runners,
            "nova_services": by_machine.get(name, []),
        }
        if m.get("cores", None) != None:
            hv["cores"] = int(m["cores"])
        if m.get("os", ""):
            hv["nova_os"] = m["os"]
        if m.get("arch", ""):
            hv["nova_arch"] = m["arch"]
        if m.get("public", ""):
            hv["nova_public"] = m["public"]
        if m.get("runner_scopes", ""):
            hv["nova_runner_scopes"] = m["runner_scopes"]
        if m.get("windows_runners", ""):
            hv["nova_windows_runners"] = m["windows_runners"]
        if m.get("windows_admin_runners", ""):
            hv["nova_windows_admin_runners"] = m["windows_admin_runners"]
        if m.get("runner_env", {}):
            renv = {}
            for rk in sorted(m["runner_env"].keys()):
                renv[rk] = _unsafe(m["runner_env"][rk])
            hv["nova_runner_env"] = renv
        if local_host and name == local_host:
            hv["ansible_connection"] = "local"
        if m.get("os", "") == "darwin":
            hv["ansible_python_interpreter"] = "/usr/bin/python3"
        if m.get("os", "").lower() == "windows":
            hv["ansible_shell_type"] = "powershell"
            groups["windows"].append(name)
            hostvars[name] = hv
            continue
        hostvars[name] = hv
        for role in m.get("roles", ["bench"]):
            if role in groups and name not in groups[role]:
                groups[role].append(name)
        if (runners > 0 or m.get("runner_scopes", "")) and name not in groups["runner"]:
            groups["runner"].append(name)

    return ok_res({
        "inventory": {
            "_meta": {"hostvars": hostvars},
            "all": {"hosts": groups["all"]},
            "bench": {"hosts": groups["bench"]},
            "runner": {"hosts": groups["runner"]},
            "services": {"hosts": groups["services"]},
            "windows": {"hosts": groups["windows"]},
        },
    })

def _canonical_json_keyed(hv):
    keys = sorted(hv.keys())
    pairs = []
    for k in keys:
        pairs.append([k, hv[k]])
    return host_json_encode(pairs)

def targets(machines, services, local_host = ""):
    built = build_inventory(machines, services, local_host)
    if not built["ok"]:
        return built
    inv = built["inventory"]
    hostvars = inv["_meta"]["hostvars"]
    digests = {}
    for host in sorted(hostvars.keys()):
        hgroups = []
        for gname in ["bench", "runner", "services", "windows"]:
            if host in inv[gname]["hosts"]:
                hgroups.append(gname)
        payload = host_json_encode([host, _canonical_json_keyed(hostvars[host]), hgroups])
        digests[host] = host_digest(payload)
    return ok_res({"targets": digests, "inventory": inv})

def query_inventory(machines, services, mode = "summary", group = "", hosts = None, host = "", local_host = ""):
    built = build_inventory(machines, services, local_host)
    if not built["ok"]:
        return built
    inv = built["inventory"]
    if host:
        if host not in inv["_meta"]["hostvars"]:
            return err("unknown_host", "no machine named '" + host + "'", "available: " + ",".join(inv["all"]["hosts"]))
        return ok_res({"host": host, "hostvars": inv["_meta"]["hostvars"][host]})
    if mode == "list":
        return ok_res({"inventory": inv})
    if group:
        if group not in ["all", "bench", "runner", "services", "windows"]:
            return err("unknown_group", "unknown group '" + group + "'", "use all, bench, runner, services, windows")
        selected = inv[group]["hosts"]
        return ok_res({"group": group, "hosts": selected, "hostvars": {h: inv["_meta"]["hostvars"][h] for h in selected}})
    if hosts != None:
        filtered = []
        for h in hosts:
            if h not in inv["_meta"]["hostvars"]:
                return err("unknown_host", "unknown host '" + h + "'", "available: " + ",".join(inv["all"]["hosts"]))
            filtered.append(h)
        return ok_res({"hosts": filtered, "hostvars": {h: inv["_meta"]["hostvars"][h] for h in filtered}})
    return ok_res({
        "summary": {
            "all": len(inv["all"]["hosts"]),
            "bench": len(inv["bench"]["hosts"]),
            "runner": len(inv["runner"]["hosts"]),
            "services": len(inv["services"]["hosts"]),
            "windows": len(inv["windows"]["hosts"]),
            "hosts": inv["all"]["hosts"],
        },
    })

def _assert(cond, msg):
    if not cond:
        fail(msg)

def test_inventory():
    machines = [
        {"name": "b1", "address": "10.0.0.1", "user": "glenn", "os": "linux", "arch": "amd64", "cores": 32, "roles": ["bench", "runner"], "runners": 4},
        {"name": "m5", "address": "10.0.0.2", "user": "glenn", "os": "darwin", "arch": "arm64", "cores": 18, "roles": ["bench"]},
        {"name": "win1", "address": "10.0.0.3", "user": "runner", "os": "windows", "arch": "amd64", "roles": ["runner"]},
    ]
    services = [{"name": "svc1", "machine": "b1", "argv": ["/bin/srv", "{{not_tpl}}"], "keepalive": True, "enabled": True}]
    bad_inv = build_inventory(machines, services)
    _assert(not bad_inv["ok"] and bad_inv["code"] == "corrupt_service", "service template injection blocked")

    clean_svcs = [{"name": "svc1", "machine": "b1", "argv": ["/bin/srv", "--port=8080"], "keepalive": True, "enabled": True}]
    res = build_inventory(machines, clean_svcs, local_host = "m5")
    _assert(res["ok"], "clean inventory builds")
    inv = res["inventory"]
    _assert("win1" in inv["windows"]["hosts"] and "win1" not in inv["bench"]["hosts"] and "win1" not in inv["runner"]["hosts"], "windows isolated from worker groups")
    _assert(inv["_meta"]["hostvars"]["m5"]["ansible_python_interpreter"] == "/usr/bin/python3", "mac python path set")
    _assert(inv["_meta"]["hostvars"]["m5"]["ansible_connection"] == "local", "local host connection set")
    _assert(inv["_meta"]["hostvars"]["b1"]["nova_services"][0]["argv"][0] == {"__ansible_unsafe": "/bin/srv"}, "argv marked __ansible_unsafe")

    t = targets(machines, clean_svcs)
    _assert(t["ok"] and len(t["targets"]["b1"]) == 64, "targets returns 64-hex digests")
    q = query_inventory(machines, clean_svcs, group = "bench")
    _assert(q["ok"] and q["hosts"] == ["b1", "m5"], "group filter works")
    return True

def test_inventory_blocks_template_injection_in_all_fields():
    m_bad_scope = {"name": "b1", "address": "10.0.0.1", "user": "nova", "os": "linux", "arch": "amd64", "runner_scopes": "{{ lookup('pipe','id') }}"}
    if build_inventory([m_bad_scope], [])["ok"]:
        fail("runner_scopes template injection must be refused")
    m_bad_pub = {"name": "b1", "address": "10.0.0.1", "user": "nova", "os": "linux", "arch": "amd64", "public": "{% raw %}"}
    if build_inventory([m_bad_pub], [])["ok"]:
        fail("public template injection must be refused")
    m_bad_env = {"name": "b1", "address": "10.0.0.1", "user": "nova", "os": "linux", "arch": "amd64", "runner_env": {"K": "{{ evil }}"}}
    if build_inventory([m_bad_env], [])["ok"]:
        fail("runner_env template injection must be refused")
    s_bad_name = {"name": "{{ evil }}", "machine": "b1", "argv": ["/bin/true"]}
    m_ok = {"name": "b1", "address": "10.0.0.1", "user": "nova", "os": "linux", "arch": "amd64"}
    if build_inventory([m_ok], [s_bad_name])["ok"]:
        fail("service name template injection must be refused")
