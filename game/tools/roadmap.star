"""Game Layer S4: pure Starlark nova-roadmap replacement (bounded sexp reader, atomic evidence, marker-only render)."""

MAX_BYTES = 2 * 1024 * 1024
MAX_DEPTH = 64
MAX_NODES = 100000

def _sexp_err(reason, offset = 0):
    return {"ok": False, "reason": "sexp: " + reason + " (byte " + str(offset) + ")"}

def _is_ascii_digits(s):
    if not s:
        return False
    for ch in s.elems():
        if ch < "0" or ch > "9":
            return False
    return True

def _tokenize_sexp(text):
    if len(text) > MAX_BYTES:
        return {"ok": False, "reason": "past max-bytes bound"}
    tokens = []
    n = len(text)
    i = 0
    for _ in range(n + 1):
        if i >= n:
            break
        ch = text[i]
        if ch in " \t\r\n":
            i += 1
            continue
        if ch == ";":
            nl = text.find("\n", i)
            i = n if nl < 0 else nl + 1
            continue
        if ch in "#'`,@":
            return _sexp_err("evaluation/dispatch form '" + ch + "' is refused", i)
        if ch == "(":
            tokens.append({"kind": "(", "offset": i})
            i += 1
            continue
        if ch == ")":
            tokens.append({"kind": ")", "offset": i})
            i += 1
            continue
        if ch == "\"":
            start = i
            i += 1
            s = ""
            closed = False
            for _ in range(n - start + 1):
                if i >= n:
                    break
                c = text[i]
                if c == "\"":
                    i += 1
                    closed = True
                    break
                if c == "\\":
                    if i + 1 >= n:
                        return _sexp_err("unterminated escape", i)
                    esc = text[i + 1]
                    if esc == "n":
                        s += "\n"
                    elif esc == "t":
                        s += "\t"
                    elif esc == "r":
                        s += "\r"
                    else:
                        s += esc
                    i += 2
                else:
                    s += c
                    i += 1
            if not closed:
                return _sexp_err("unterminated string", start)
            tokens.append({"kind": "str", "val": s, "offset": start})
            continue
        # Atom: keyword, integer, or bare symbol
        start = i
        atom = ""
        for _ in range(n - start + 1):
            if i >= n:
                break
            c = text[i]
            if c in " \t\r\n();\"":
                break
            if c in "#'`,@":
                return _sexp_err("dispatch character inside atom", i)
            atom += c
            i += 1
        if atom.startswith(":"):
            if len(atom) < 2:
                return _sexp_err("empty keyword", start)
            tokens.append({"kind": "kw", "val": atom[1:], "offset": start})
        elif _is_ascii_digits(atom) or (len(atom) > 1 and atom[0] == "-" and _is_ascii_digits(atom[1:])):
            tokens.append({"kind": "int", "val": int(atom), "offset": start})
        else:
            tokens.append({"kind": "sym", "val": atom, "offset": start})
    return {"ok": True, "tokens": tokens}

def parse_sexp_forms(text):
    """Non-recursive bounded stack parser returning {ok, forms} (top-level sequence of restricted forms)."""
    lex = _tokenize_sexp(text)
    if not lex["ok"]:
        return lex
    stack = [[]]
    nodes = 0
    for tok in lex["tokens"]:
        k = tok["kind"]
        if k == "(":
            if len(stack) >= MAX_DEPTH:
                return _sexp_err("exceeds max depth", tok["offset"])
            stack.append([])
        elif k == ")":
            if len(stack) <= 1:
                return _sexp_err("unexpected ')'", tok["offset"])
            lst = stack.pop()
            nodes += 1
            if nodes > MAX_NODES:
                return _sexp_err("exceeds max nodes", tok["offset"])
            stack[-1].append({"kind": "list", "list": lst})
        else:
            nodes += 1
            if nodes > MAX_NODES:
                return _sexp_err("exceeds max nodes", tok["offset"])
            stack[-1].append(tok)
    if len(stack) != 1:
        return _sexp_err("unclosed '(' at EOF", len(text))
    return {"ok": True, "forms": stack[0]}

def _plist_map(form):
    if form["kind"] != "list" or len(form["list"]) % 2 != 0:
        return None, "expected even-length property list"
    out = {}
    items = form["list"]
    for i in range(0, len(items), 2):
        if items[i]["kind"] != "kw":
            return None, "expected :keyword key in plist"
        k = items[i]["val"]
        if k in out:
            return None, "duplicate key :" + k
        out[k] = items[i + 1]
    return out, ""

def _str_list(form):
    if form == None or form["kind"] != "list":
        return None
    out = []
    for item in form["list"]:
        if item["kind"] != "str":
            return None
        out.append(item["val"])
    return out

def _check_task(node):
    st = node["state"]
    if st not in ["unknown", "todo", "doing", "done"]:
        return "task '" + node["id"] + "' has unknown state '" + st + "'"
    if st == "done":
        ev = node.get("evidence", [])
        if not ev:
            return "task '" + node["id"] + "' is :done with no :evidence"
        for e in ev:
            if not e.strip():
                return "task '" + node["id"] + "' has blank evidence string"
    return ""

def parse_roadmap(sexp_text, overlay_texts = []):
    """Parses roadmap.sexp and atomically applies evidence overlays."""
    parsed = parse_sexp_forms(sexp_text)
    if not parsed["ok"]:
        return parsed
    if len(parsed["forms"]) != 1:
        return {"ok": False, "reason": "roadmap file must hold exactly one form"}
    root_map, err = _plist_map(parsed["forms"][0])
    if root_map == None:
        return {"ok": False, "reason": "top: " + err}
    root_f = root_map.get("root")
    page_f = root_map.get("page")
    nodes_f = root_map.get("nodes")
    if root_f == None or root_f["kind"] != "str" or page_f == None or nodes_f == None or nodes_f["kind"] != "list":
        return {"ok": False, "reason": "top requires :root, :page, and :nodes list"}

    nodes = {}
    for nf in nodes_f["list"]:
        nm, nerr = _plist_map(nf)
        if nm == None:
            return {"ok": False, "reason": "node: " + nerr}
        idf = nm.get("id")
        tf = nm.get("type")
        if idf == None or idf["kind"] != "str" or not idf["val"].strip() or tf == None or tf["kind"] != "kw":
            return {"ok": False, "reason": "node requires non-empty :id and :type keyword"}
        nid = idf["val"]
        if nid in nodes:
            return {"ok": False, "reason": "duplicate node id '" + nid + "'"}
        ntyp = tf["val"]
        title = nm["title"]["val"] if "title" in nm and nm["title"]["kind"] == "str" else ""
        if ntyp == "task":
            st = nm["state"]["val"] if "state" in nm and nm["state"]["kind"] == "kw" else "todo"
            ev = _str_list(nm.get("evidence")) if "evidence" in nm else []
            if ev == None:
                return {"ok": False, "reason": "task '" + nid + "' :evidence must be list of strings"}
            node = {"id": nid, "type": "task", "title": title, "state": st, "evidence": ev}
            cerr = _check_task(node)
            if cerr:
                return {"ok": False, "reason": cerr}
            nodes[nid] = node
        elif ntyp == "work-set":
            ch = _str_list(nm.get("children"))
            if not ch:
                return {"ok": False, "reason": "work-set '" + nid + "' requires non-empty :children"}
            nodes[nid] = {"id": nid, "type": "work-set", "title": title, "children": ch}
        elif ntyp == "roadmap":
            if "text" in nm:
                return {"ok": False, "reason": "area '" + nid + "' carries :text; prose lives only in ROADMAP.md"}
            rows = []
            cols = []
            cells = {}
            for rf in nm["rows"]["list"]:
                rl = rf["list"]
                rows.append({"id": rl[0]["val"], "title": rl[1]["val"], "later": len(rl) >= 4 and rl[2]["val"] == "later"})
            for cf in nm["columns"]["list"]:
                cl = cf["list"]
                cols.append({"id": cl[0]["val"], "title": cl[1]["val"]})
            for xf in nm["cells"]["list"]:
                xl = xf["list"]
                cells[xl[0]["val"] + "|" + xl[1]["val"]] = xl[2]["val"]
            nodes[nid] = {"id": nid, "type": "roadmap", "title": title, "rows": rows, "columns": cols, "cells": cells}
        else:
            return {"ok": False, "reason": "unknown node type :" + ntyp}

    page_m, perr = _plist_map(page_f)
    if page_m == None:
        return {"ok": False, "reason": ":page: " + perr}
    areas = _str_list(page_m.get("roadmaps"))
    if not areas:
        return {"ok": False, "reason": ":page requires non-empty :roadmaps"}

    # Check references and bounded cycle freedom iteratively.
    for nid, nd in nodes.items():
        refs = nd.get("children", []) if nd["type"] == "work-set" else (list(nd["cells"].values()) if nd["type"] == "roadmap" else [])
        for r in refs:
            if r not in nodes:
                return {"ok": False, "reason": "dangling node reference '" + r + "' from '" + nid + "'"}
    for start in nodes.keys():
        visiting = {start: True}
        stack = [{"id": start, "idx": 0}]
        for _ in range(len(nodes) * 8 + 16):
            if not stack:
                break
            top = stack[-1]
            nd = nodes[top["id"]]
            kids = nd.get("children", []) if nd["type"] == "work-set" else (list(nd["cells"].values()) if nd["type"] == "roadmap" else [])
            if top["idx"] < len(kids):
                nxt = kids[top["idx"]]
                top["idx"] += 1
                if visiting.get(nxt, False):
                    return {"ok": False, "reason": "cycle detected at '" + nxt + "'"}
                visiting[nxt] = True
                stack.append({"id": nxt, "idx": 0})
            else:
                visiting.pop(top["id"])
                stack.pop()

    # Apply evidence overlays atomically.
    for ov_text in overlay_texts:
        ov_p = parse_sexp_forms(ov_text)
        if not ov_p["ok"]:
            return ov_p
        moves = []
        for entry_f in ov_p["forms"]:
            em, eerr = _plist_map(entry_f)
            if em == None:
                return {"ok": False, "reason": "overlay: " + eerr}
            tid = em["id"]["val"] if "id" in em and em["id"]["kind"] == "str" else ""
            if tid not in nodes or nodes[tid]["type"] != "task":
                return {"ok": False, "reason": "overlay references unknown task '" + tid + "'"}
            st = em["state"]["val"] if "state" in em and em["state"]["kind"] == "kw" else ""
            ev = _str_list(em["evidence"]) if "evidence" in em else list(nodes[tid]["evidence"])
            if ev == None:
                return {"ok": False, "reason": "overlay invalid :evidence for '" + tid + "'"}
            candidate = {"id": tid, "state": st, "evidence": ev}
            cerr = _check_task(candidate)
            if cerr:
                return {"ok": False, "reason": cerr}
            moves.append(candidate)
        for mv in moves:
            nodes[mv["id"]]["state"] = mv["state"]
            nodes[mv["id"]]["evidence"] = mv["evidence"]

    return {"ok": True, "roadmap": {"root": root_f["val"], "areas": areas, "nodes": nodes}}

def _cell_done(nodes, node_id):
    stack = [node_id]
    seen = {}
    for _ in range(len(nodes) + 8):
        if not stack:
            break
        cur = stack.pop()
        if cur in seen:
            continue
        seen[cur] = True
        nd = nodes[cur]
        if nd["type"] == "task":
            if nd["state"] != "done":
                return False
        elif nd["type"] == "work-set":
            for c in nd["children"]:
                stack.append(c)
        elif nd["type"] == "roadmap":
            for c in nd["cells"].values():
                stack.append(c)
    return True

def render_area_table(roadmap, area_id, source_link):
    nodes = roadmap["nodes"]
    area = nodes[area_id]
    cols = area["columns"]
    rows = area["rows"]
    lines = []
    hdr = "| feature"
    sep = "|---"
    for c in cols:
        hdr += " | " + c["title"]
        sep += "|:---:"
    lines.append(hdr + " |")
    lines.append(sep + "|")

    green_counts = [0 for _ in cols]
    for r in rows:
        label = r["title"] + (" (later)" if r.get("later", False) else "")
        row_s = "| " + label
        for ci in range(len(cols)):
            cid = cols[ci]["id"]
            work_id = area["cells"][r["id"] + "|" + cid]
            ok = _cell_done(nodes, work_id)
            if ok:
                green_counts[ci] += 1
            row_s += " | " + ("✅" if ok else "❌")
        lines.append(row_s + " |")

    comp = "| complete"
    for g in green_counts:
        comp += " | " + str((100 * g) // len(rows)) + "%"
    lines.append(comp + " |")
    lines.append("")
    lines.append("[Source data](" + source_link + ")")
    return "\n".join(lines) + "\n"

def _find_exact_marker_line(text, marker):
    first = text.find(marker)
    if first < 0:
        return -1, marker + " is missing"
    if text.find(marker, first + len(marker)) >= 0:
        return -1, marker + " appears more than once"
    line_start = text.rfind("\n", 0, first) + 1
    nl = text.find("\n", first)
    line_end = len(text) if nl < 0 else nl
    if line_start != first or line_end != first + len(marker):
        return -1, marker + " shares its line with other text"
    return line_start, ""

def render_markdown(roadmap, page_md, source_link):
    """Replaces ONLY bytes between <!-- nova-work:<area>:start/end --> markers, preserving all prose byte-for-byte."""
    text = page_md
    for area_id in roadmap["areas"]:
        sm = "<!-- nova-work:" + area_id + ":start -->"
        em = "<!-- nova-work:" + area_id + ":end -->"
        s_pos, s_err = _find_exact_marker_line(text, sm)
        if s_err:
            return {"ok": False, "reason": s_err}
        e_pos, e_err = _find_exact_marker_line(text, em)
        if e_err:
            return {"ok": False, "reason": e_err}
        if s_pos >= e_pos:
            return {"ok": False, "reason": "end marker precedes start marker for " + area_id}
        table = render_area_table(roadmap, area_id, source_link)
        before = text[:s_pos + len(sm)]
        after = text[e_pos:]
        text = before + "\n" + table + after
    return {"ok": True, "markdown": text}

def check_markdown(roadmap, page_md, source_link):
    r = render_markdown(roadmap, page_md, source_link)
    if not r["ok"]:
        return r
    if r["markdown"] != page_md:
        return {"ok": False, "reason": "ROADMAP.md table is out of date with roadmap data"}
    return {"ok": True}

def test_roadmap_tool():
    sexp = """
(:schema 1
 :root "all"
 :page (:roadmaps ("core" "app"))
 :nodes
 ((:id "all" :type :work-set :children ("core" "app"))
  (:id "t-plat" :type :task :title "Platform" :state :done :evidence ("core_platform_test"))
  (:id "t-bus" :type :task :title "Broker" :state :todo)
  (:id "t-later" :type :task :title "Voice" :state :todo)
  (:id "core" :type :roadmap :title "Core"
   :rows (("r1" "Platform layer"))
   :columns (("done" "done"))
   :cells (("r1" "done" "t-plat")))
  (:id "app" :type :roadmap :title "Application"
   :rows (("a1" "Broker") ("a2" "Voice" :later t))
   :columns (("linux" "Linux") ("mac" "macOS"))
   :cells (("a1" "linux" "t-bus") ("a1" "mac" "t-bus") ("a2" "linux" "t-later") ("a2" "mac" "t-later")))))
"""
    overlay = """(:id "t-bus" :state :done :evidence ("app_broker_test: 93 checks, 0 failed"))"""
    parsed = parse_roadmap(sexp, [overlay])
    if not parsed["ok"]:
        fail("parse_roadmap failed: " + parsed["reason"])

    prefix = "# Roadmap Title\n\nHand-written intro prose — exact unicode & spacing!  \n\n<!-- nova-work:core:start -->\n"
    mid = "<!-- nova-work:core:end -->\n\nMiddle paragraph must remain untouched byte-for-byte.\n\n<!-- nova-work:app:start -->\n"
    suffix = "<!-- nova-work:app:end -->\n\nTrailing prose paragraph (keep verbatim).\n"
    page = prefix + "old\n" + mid + "old2\n" + suffix

    rendered = render_markdown(parsed["roadmap"], page, "docs/roadmap.sexp")
    if not rendered["ok"]:
        fail("render_markdown failed: " + rendered["reason"])
    out = rendered["markdown"]
    if not out.startswith(prefix) or not out.endswith(suffix) or mid not in out:
        fail("prose outside markers was altered!")
    if "✅" not in out or "❌" not in out or "Voice (later)" not in out or "| complete | 100% |" not in out or "| complete | 50% | 50% |" not in out:
        fail("rendered roadmap table content mismatch: " + out)

    if not check_markdown(parsed["roadmap"], out, "docs/roadmap.sexp")["ok"]:
        fail("check_markdown rejected rendered page")
    if check_markdown(parsed["roadmap"], page, "docs/roadmap.sexp")["ok"]:
        fail("check_markdown must detect stale table")

    # Refuse :done without :evidence and dispatch macro forms
    bad_done = parse_roadmap("""(:schema 1 :root "t1" :page (:roadmaps ("a1")) :nodes ((:id "t1" :type :task :title "X" :state :done) (:id "a1" :type :roadmap :rows (("r" "R")) :columns (("c" "C")) :cells (("r" "c" "t1")))))""")
    bad_eval = parse_sexp_forms("'(eval me)")
    if bad_done["ok"] or bad_eval["ok"]:
        fail("must refuse evidentially empty :done task and quote dispatch")

    # Unicode digits (superscript 2, Arabic-Indic 0) must not pass .isdigit() and crash int(...)
    uni_sexp = parse_sexp_forms("(item \u00b2 -\u0660 42 -7)")
    if not uni_sexp["ok"]:
        fail("parse_sexp_forms failed on unicode digit symbols: " + uni_sexp.get("reason", ""))
    uni_items = uni_sexp["forms"][0]["list"]
    if (uni_items[1]["kind"] != "sym" or uni_items[1]["val"] != "\u00b2" or
            uni_items[2]["kind"] != "sym" or uni_items[2]["val"] != "-\u0660" or
            uni_items[3]["kind"] != "int" or uni_items[3]["val"] != 42 or
            uni_items[4]["kind"] != "int" or uni_items[4]["val"] != -7):
        fail("unicode digits must remain symbols while ASCII digits parse as ints")
