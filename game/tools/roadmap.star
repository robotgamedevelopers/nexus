"""Game Layer S4: pure Starlark nova-roadmap replacement (bounded sexp reader, atomic evidence, marker-only render)."""

MAX_BYTES = 2 * 1024 * 1024
MAX_DEPTH = 64
MAX_NODES = 100000

def _sexp_err(reason, offset = 0):
    return {"ok": False, "reason": "sexp: " + reason + " (byte " + str(offset) + ")"}

def _is_ascii_digits(s):
    if not s:
        return False
    for i in range(len(s)):
        if s[i] < "0" or s[i] > "9":
            return False
    return True

def _tokenize_sexp(text):
    if type(text) != "string":
        return {"ok": False, "reason": "sexp: input must be a string"}
    if "\x00" in text:
        return {"ok": False, "reason": "sexp: NUL byte is forbidden"}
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
    if type(sexp_text) != "string" or type(overlay_texts) != "list":
        return {"ok": False, "reason": "roadmap inputs must be string and list"}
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
            rows_f = nm.get("rows")
            cols_f = nm.get("columns")
            cells_f = nm.get("cells")
            if rows_f == None or rows_f["kind"] != "list" or cols_f == None or cols_f["kind"] != "list" or cells_f == None or cells_f["kind"] != "list":
                return {"ok": False, "reason": "area '" + nid + "' requires :rows, :columns, and :cells lists"}
            rows = []
            row_ids = {}
            cols = []
            col_ids = {}
            cells = {}
            for rf in rows_f["list"]:
                if rf["kind"] != "list" or len(rf["list"]) < 2 or rf["list"][0]["kind"] != "str" or rf["list"][1]["kind"] != "str":
                    return {"ok": False, "reason": "area '" + nid + "' row entry must be (id title ...)"}
                rl = rf["list"]
                rid = rl[0]["val"]
                if not rid or rid in row_ids:
                    return {"ok": False, "reason": "area '" + nid + "' has empty or duplicate row id '" + rid + "'"}
                row_ids[rid] = True
                later = len(rl) >= 4 and rl[2]["kind"] == "kw" and rl[2]["val"] == "later" and rl[3]["kind"] == "sym" and rl[3]["val"] == "t"
                rows.append({"id": rid, "title": rl[1]["val"], "later": later})
            for cf in cols_f["list"]:
                if cf["kind"] != "list" or len(cf["list"]) < 2 or cf["list"][0]["kind"] != "str" or cf["list"][1]["kind"] != "str":
                    return {"ok": False, "reason": "area '" + nid + "' column entry must be (id title)"}
                cl = cf["list"]
                cid = cl[0]["val"]
                if not cid or cid in col_ids:
                    return {"ok": False, "reason": "area '" + nid + "' has empty or duplicate column id '" + cid + "'"}
                col_ids[cid] = True
                cols.append({"id": cid, "title": cl[1]["val"]})
            if not rows or not cols:
                return {"ok": False, "reason": "area '" + nid + "' requires non-empty :rows and :columns"}
            for xf in cells_f["list"]:
                if xf["kind"] != "list" or len(xf["list"]) != 3 or xf["list"][0]["kind"] != "str" or xf["list"][1]["kind"] != "str" or xf["list"][2]["kind"] != "str":
                    return {"ok": False, "reason": "area '" + nid + "' cell entry must be (row_id col_id node_id)"}
                xl = xf["list"]
                ck = xl[0]["val"] + "|" + xl[1]["val"]
                if xl[0]["val"] not in row_ids or xl[1]["val"] not in col_ids:
                    return {"ok": False, "reason": "area '" + nid + "' cell references unknown row/column"}
                if ck in cells:
                    return {"ok": False, "reason": "area '" + nid + "' has duplicate cell '" + ck + "'"}
                cells[ck] = xl[2]["val"]
            for rid in row_ids.keys():
                for cid in col_ids.keys():
                    if (rid + "|" + cid) not in cells:
                        return {"ok": False, "reason": "area '" + nid + "' missing cell for " + rid + "|" + cid}
            nodes[nid] = {"id": nid, "type": "roadmap", "title": title, "rows": rows, "columns": cols, "cells": cells}
        else:
            return {"ok": False, "reason": "unknown node type :" + ntyp}

    page_m, perr = _plist_map(page_f)
    if page_m == None:
        return {"ok": False, "reason": ":page: " + perr}
    areas = _str_list(page_m.get("roadmaps"))
    if not areas:
        return {"ok": False, "reason": ":page requires non-empty :roadmaps"}
    for aid in areas:
        if aid not in nodes or nodes[aid]["type"] != "roadmap":
            return {"ok": False, "reason": ":page references missing or non-roadmap area '" + aid + "'"}

    # Check references and bounded O(V+E) cycle freedom iteratively.
    if root_f["val"] not in nodes:
        return {"ok": False, "reason": ":root '" + root_f["val"] + "' not found in :nodes"}
    edge_count = 0
    for nid, nd in nodes.items():
        refs = nd.get("children", []) if nd["type"] == "work-set" else (list(nd["cells"].values()) if nd["type"] == "roadmap" else [])
        edge_count += len(refs)
        for r in refs:
            if r not in nodes:
                return {"ok": False, "reason": "dangling node reference '" + r + "' from '" + nid + "'"}
    done = {}
    for start in nodes.keys():
        if start in done:
            continue
        visiting = {start: True}
        stack = [{"id": start, "idx": 0}]
        for _ in range(len(nodes) + edge_count + 16):
            if not stack:
                break
            top = stack[-1]
            nd = nodes[top["id"]]
            kids = nd.get("children", []) if nd["type"] == "work-set" else (list(nd["cells"].values()) if nd["type"] == "roadmap" else [])
            if top["idx"] < len(kids):
                nxt = kids[top["idx"]]
                top["idx"] += 1
                if nxt in done:
                    continue
                if visiting.get(nxt, False):
                    return {"ok": False, "reason": "cycle detected at '" + nxt + "'"}
                visiting[nxt] = True
                stack.append({"id": nxt, "idx": 0})
            else:
                visiting.pop(top["id"])
                done[top["id"]] = True
                stack.pop()

    # Apply evidence overlays atomically.
    for ov_text in overlay_texts:
        if type(ov_text) != "string":
            return {"ok": False, "reason": "overlay text must be a string"}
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
    seen = {node_id: True}
    for _ in range(len(nodes) + 1):
        if not stack:
            break
        cur = stack.pop()
        nd = nodes[cur]
        if nd["type"] == "task":
            if nd["state"] != "done":
                return False
        elif nd["type"] == "work-set":
            for c in nd["children"]:
                if c not in seen:
                    seen[c] = True
                    stack.append(c)
        elif nd["type"] == "roadmap":
            for c in nd["cells"].values():
                if c not in seen:
                    seen[c] = True
                    stack.append(c)
    return True

def _safe_md_cell(s):
    return s.replace("\r", " ").replace("\n", " ").replace("|", "/")

def render_area_table(roadmap, area_id, source_link):
    nodes = roadmap["nodes"]
    area = nodes[area_id]
    cols = area["columns"]
    rows = area["rows"]
    lines = []
    hdr = "| feature"
    sep = "|---"
    for c in cols:
        hdr += " | " + _safe_md_cell(c["title"])
        sep += "|:---:"
    lines.append(hdr + " |")
    lines.append(sep + "|")

    green_counts = [0 for _ in cols]
    for r in rows:
        label = _safe_md_cell(r["title"]) + (" (later)" if r.get("later", False) else "")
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
    if type(roadmap) != "dict" or type(page_md) != "string" or type(source_link) != "string":
        return {"ok": False, "reason": "invalid render_markdown arguments"}
    if "\n" in source_link or "\r" in source_link or "<!-- nova-work:" in source_link:
        return {"ok": False, "reason": "source_link contains newline or marker injection"}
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

    # Refuse :done without :evidence, dispatch macro forms, missing cell/rows, missing area, diamond+cycle, Unicode digits
    bad_done = parse_roadmap("""(:schema 1 :root "t1" :page (:roadmaps ("a1")) :nodes ((:id "t1" :type :task :title "X" :state :done) (:id "a1" :type :roadmap :rows (("r" "R")) :columns (("c" "C")) :cells (("r" "c" "t1")))))""")
    bad_eval = parse_sexp_forms("'(eval me)")
    bad_missing_cell = parse_roadmap("""(:schema 1 :root "a1" :page (:roadmaps ("a1")) :nodes ((:id "t1" :type :task :title "X" :state :todo) (:id "a1" :type :roadmap :rows (("r" "R")) :columns (("c" "C")) :cells ())))""")
    bad_empty_rows = parse_roadmap("""(:schema 1 :root "a1" :page (:roadmaps ("a1")) :nodes ((:id "a1" :type :roadmap :rows () :columns (("c" "C")) :cells ())))""")
    bad_missing_area = parse_roadmap("""(:schema 1 :root "t1" :page (:roadmaps ("missing")) :nodes ((:id "t1" :type :task :title "X" :state :todo)))""")
    bad_unicode_int = parse_sexp_forms("(²)")
    bad_cycle = parse_roadmap("""(:schema 1 :root "w1" :page (:roadmaps ("a1")) :nodes ((:id "w1" :type :work-set :children ("w2")) (:id "w2" :type :work-set :children ("w1")) (:id "a1" :type :roadmap :rows (("r" "R")) :columns (("c" "C")) :cells (("r" "c" "w1")))))""")
    if bad_done["ok"] or bad_eval["ok"] or bad_missing_cell["ok"] or bad_empty_rows["ok"] or bad_missing_area["ok"] or bad_cycle["ok"]:
        fail("must refuse malformed roadmap, missing cell/area, empty rows, and cycles")
    if not bad_unicode_int["ok"] or bad_unicode_int["forms"][0]["list"][0]["kind"] != "sym":
        fail("non-ASCII digit must parse as sym instead of crashing int()")
    if render_markdown(parsed["roadmap"], out, "docs/roadmap.sexp\n<!-- nova-work:core:end -->")["ok"]:
        fail("source_link marker injection must refuse")
    # Regression: shared :done subtree in diamond DAG must never saturate _cell_done and hide a :todo child
    dag_nodes = (
        "(:schema 1 :root \"root\" :page (:roadmaps (\"a1\")) :nodes ("
        + "(:id \"t_done\" :type :task :title \"Done\" :state :done :evidence (\"PR #1\")) "
        + "(:id \"t_todo\" :type :task :title \"Todo\" :state :todo) "
        + "(:id \"w_shared\" :type :work-set :children (\"t_done\")) "
        + "(:id \"root\" :type :work-set :children (\"t_todo\" "
        + " ".join(["\"w_shared\"" for _ in range(15)])
        + ")) "
        + "(:id \"a1\" :type :roadmap :rows ((\"r\" \"R\")) :columns ((\"c\" \"C\")) :cells ((\"r\" \"c\" \"root\")))))"
    )
    dag = parse_roadmap(dag_nodes)
    if not dag["ok"]:
        fail("diamond DAG must parse cleanly: " + dag.get("reason", ""))
    dag_page = "<!-- nova-work:a1:start -->\n<!-- nova-work:a1:end -->\n"
    dag_md = render_markdown(dag["roadmap"], dag_page, "docs/roadmap.sexp")
    if not dag_md["ok"]:
        fail("diamond DAG render failed: " + dag_md.get("reason", ""))
    if "❌" not in dag_md["markdown"] or "✅" in dag_md["markdown"]:
        fail("diamond DAG with :todo child must render as pending, never saturate to done")
