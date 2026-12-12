"""Game Layer S4: pure Starlark nova-cairn replacement (store open/append/receipt/index, BM25, verify, self_talk)."""

POLICIES = ["never", "manual", "deferred", "immediate"]
RESERVED_WIN = ["con", "prn", "aux", "nul", "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9", "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"]
BAD_ID_CHARS = "/\\:*?\"<>| \u0000\u0001\u0002\u0003\u0004\u0005\u0006\u0007\u0008\u0009\u000a\u000b\u000c\u000d\u000e\u000f\u0010\u0011\u0012\u0013\u0014\u0015\u0016\u0017\u0018\u0019\u001a\u001b\u001c\u001d\u001e\u001f\u007f"
STOPWORDS = {
    "the": True, "a": True, "an": True, "and": True, "or": True, "of": True, "to": True,
    "in": True, "on": True, "for": True, "with": True, "as": True, "at": True, "by": True,
    "from": True, "is": True, "are": True, "was": True, "were": True, "be": True, "been": True,
    "it": True, "its": True, "this": True, "that": True, "these": True, "those": True,
    "before": True, "after": True, "into": True, "over": True, "under": True, "per": True, "via": True,
}

def valid_entry_id(s):
    if type(s) != "string" or len(s) == 0 or len(s) > 128 or ".." in s or s.startswith(".") or s.endswith("."):
        return False
    only_dots = True
    for i in range(len(s)):
        ch = s[i]
        if ch in BAD_ID_CHARS:
            return False
        if ch != ".":
            only_dots = False
    if only_dots:
        return False
    base = s.split(".")[0].lower()
    return base not in RESERVED_WIN

def _clone_store(store):
    if type(store) != "dict":
        return None
    sessions = store.get("sessions", {})
    entries = store.get("entries", {})
    log = store.get("log", [])
    if type(sessions) != "dict" or type(entries) != "dict" or type(log) != "list":
        return None
    return {
        "sessions": dict(sessions),
        "entries": dict(entries),
        "log": list(log),
    }

def cairn_open(store, session, source, stamp, publish = "never"):
    if type(store) != "dict":
        return {"outcome": "refused", "reason": "invalid store"}
    if not valid_entry_id(session):
        return {"outcome": "refused", "reason": "invalid session id"}
    if type(publish) != "string" or publish not in POLICIES:
        return {"outcome": "refused", "reason": "invalid publish policy"}
    if type(source) != "string" or type(stamp) != "string":
        return {"outcome": "refused", "reason": "invalid source or stamp"}
    st = _clone_store(store)
    if st == None:
        return {"outcome": "refused", "reason": "invalid store"}
    existing = st["sessions"].get(session)
    if existing != None:
        if (publish and existing["publish"] != publish) or (source and source != existing["source"]):
            return {"outcome": "conflict", "reason": "session '" + session + "' already open with publish=" + existing["publish"]}
        return {"outcome": "ok", "changed": False, "store": st, "record": existing}
    rec = {"session": session, "source": source, "publish": publish, "stamp": stamp}
    st["sessions"][session] = rec
    st["log"].append({"event": "open", "session": session, "stamp": stamp, "publish": publish, "source": source})
    return {"outcome": "ok", "changed": True, "store": st, "record": rec}

def cairn_append(store, session, entry_id, text, source, stamp, publish = ""):
    if type(store) != "dict":
        return {"outcome": "refused", "reason": "invalid store"}
    if not valid_entry_id(session) or not valid_entry_id(entry_id):
        return {"outcome": "refused", "reason": "invalid session or entry id"}
    if type(text) != "string" or not text.strip():
        return {"outcome": "refused", "reason": "empty entry text"}
    if type(source) != "string" or type(stamp) != "string" or type(publish) != "string":
        return {"outcome": "refused", "reason": "invalid source, stamp, or publish type"}
    if publish != "" and publish not in POLICIES:
        return {"outcome": "refused", "reason": "invalid publish policy '" + publish + "'"}
    st = _clone_store(store)
    if st == None:
        return {"outcome": "refused", "reason": "invalid store"}
    sess = st["sessions"].get(session)
    if sess == None:
        pol = publish if publish else "manual"
        opened = cairn_open(st, session, source, stamp, pol)
        if opened["outcome"] != "ok":
            return opened
        st = opened["store"]
        sess = st["sessions"][session]
    elif publish and publish != sess["publish"]:
        return {"outcome": "conflict", "reason": "session '" + session + "' holds publish=" + sess["publish"]}

    key = session + "/" + entry_id
    existing = st["entries"].get(key)
    if existing != None:
        if existing["text"] == text:
            return {"outcome": "ok", "duplicate": True, "store": st, "entry": existing}
        return {"outcome": "conflict", "reason": "entry '" + key + "' exists with different text (immutable store)"}

    entry = {
        "session": session,
        "id": entry_id,
        "stamp": stamp,
        "source": source if source else sess["source"],
        "publish": sess["publish"],
        "text": text,
    }
    st["entries"][key] = entry
    st["log"].append({"event": "append", "session": session, "entry": entry_id, "stamp": stamp, "publish": entry["publish"]})
    return {"outcome": "ok", "duplicate": False, "store": st, "entry": entry}

def cairn_receipt(store, session):
    if type(store) != "dict" or type(session) != "string":
        return []
    entries = store.get("entries", {})
    if type(entries) != "dict":
        return []
    rows = []
    for _, e in entries.items():
        if type(e) == "dict" and e.get("session") == session:
            rows.append(e)
    return sorted(rows, key = lambda r: (str(r.get("stamp", "")), str(r.get("id", ""))))

def cairn_index(store):
    if type(store) != "dict":
        return []
    entries = store.get("entries", {})
    if type(entries) != "dict":
        return []
    rows = [e for e in entries.values() if type(e) == "dict"]
    return sorted(rows, key = lambda r: (str(r.get("stamp", "")), str(r.get("session", "")), str(r.get("id", ""))))

def _normalize_text(s):
    strip_chars = "*_`>#|[]()"
    out = ""
    space = False
    for i in range(len(s)):
        ch = s[i]
        if ch in strip_chars:
            continue
        if ch in " \t\r\n":
            if not space and len(out) > 0:
                out += " "
            space = True
        else:
            out += ch.lower()
            space = False
    return out.strip()

def _tokenize(s):
    norm = _normalize_text(s)
    alnum = "abcdefghijklmnopqrstuvwxyz0123456789'"
    tokens = []
    cur = ""
    for i in range(len(norm)):
        ch = norm[i]
        if ch in alnum:
            cur += ch
        else:
            tok = cur.strip("'")
            if len(tok) >= 2:
                tokens.append(tok)
            cur = ""
    tok = cur.strip("'")
    if len(tok) >= 2:
        tokens.append(tok)
    return tokens

def _ln(x):
    """Bounded Starlark IEEE-float natural logarithm via 2^e normalization + artanh series."""
    if x <= 0.0:
        return 0.0
    m = float(x)
    e = 0
    for _ in range(64):
        if m >= 2.0:
            m = m / 2.0
            e = e + 1
        elif m < 1.0:
            m = m * 2.0
            e = e - 1
        else:
            break
    y = (m - 1.0) / (m + 1.0)
    y2 = y * y
    term = y
    total = 0.0
    for k in range(12):
        total = total + term / float(2 * k + 1)
        term = term * y2
    return 2.0 * total + float(e) * 0.6931471805599453

def _strip_frontmatter(text):
    if not text.startswith("---\n"):
        return {}, text
    end = text.find("\n---\n", 4)
    if end < 0:
        return {}, text
    meta = {}
    for line in text[4:end].split("\n"):
        colon = line.find(":")
        if colon > 0:
            meta[line[:colon].strip()] = line[colon + 1:].strip()
    return meta, text[end + 5:]

def cairn_bm25_search(docs, query_text, k = 5):
    """Pure Starlark nova-memory/2 BM25 search across docs ([{file, text, class}] or {file: text})."""
    if type(query_text) != "string" or type(k) != "int" or k <= 0:
        return []
    doc_list = []
    if type(docs) == "dict":
        for name in sorted(docs.keys()):
            if type(docs[name]) == "string":
                doc_list.append({"file": name, "text": docs[name], "class": "."})
    elif type(docs) == "list":
        doc_list = list(docs)

    chunks = []
    df = {}
    total_len = 0
    for d in doc_list:
        if type(d) != "dict" or type(d.get("text", "")) != "string":
            continue
        meta, body = _strip_frontmatter(d["text"].replace("\r\n", "\n"))
        paras = body.split("\n\n")
        for p in paras:
            toks = _tokenize(p)
            if len(toks) < 3:
                continue
            tf = {}
            for t in toks:
                tf[t] = tf.get(t, 0) + 1
            for t in tf.keys():
                df[t] = df.get(t, 0) + 1
            total_len += len(toks)
            chunks.append({"id": len(chunks), "file": d.get("file", ""), "text": p.strip(), "terms": tf, "n": len(toks), "meta": meta})

    if not chunks:
        return []

    avg = float(total_len) / float(len(chunks))
    q_raw = _tokenize(query_text)
    has_content = False
    for t in q_raw:
        if not STOPWORDS.get(t, False):
            has_content = True
            break
    seen_q = {}
    q_terms = []
    for t in q_raw:
        if t in seen_q:
            continue
        if has_content and STOPWORDS.get(t, False):
            continue
        seen_q[t] = True
        q_terms.append(t)

    n_docs = float(len(chunks))
    scored = []
    for ch in chunks:
        score = 0.0
        for t in q_terms:
            tf_val = ch["terms"].get(t, 0)
            if tf_val == 0:
                continue
            n_df = float(df.get(t, 0))
            idf = _ln(1.0 + (n_docs - n_df + 0.5) / (n_df + 0.5))
            tf_f = float(tf_val)
            score += idf * tf_f * 2.2 / (tf_f + 1.2 * (0.25 + 0.75 * float(ch["n"]) / avg))
        if score > 0.0:
            scored.append({"file": ch["file"], "score": score, "text": ch["text"], "chunk_id": ch["id"]})

    scored = sorted(scored, key = lambda h: (-h["score"], h["chunk_id"]))
    seen_files = {}
    out = []
    for h in scored:
        if h["file"] not in seen_files and len(out) < k:
            seen_files[h["file"]] = True
            out.append(h)
    return out

def document_search(docs, query_text, k = 5):
    return cairn_bm25_search(docs, query_text, k)

def _mask_markdown_code(text):
    lines = text.replace("\r\n", "\n").split("\n")
    out = []
    in_fence = ""
    for ln in lines:
        s = ln.lstrip(" \t")
        if s.startswith("```") or s.startswith("~~~"):
            tok = s[:3]
            if not in_fence:
                in_fence = tok
            elif tok == in_fence:
                in_fence = ""
            out.append("")
        elif in_fence:
            out.append("")
        else:
            # Strip inline `...` pairs cleanly.
            cleaned = ""
            in_code = False
            for i in range(len(ln)):
                if ln[i] == "`":
                    in_code = not in_code
                elif not in_code:
                    cleaned += ln[i]
            out.append(cleaned)
    return "\n".join(out)

def _rel_dir(file_path):
    idx = file_path.rfind("/")
    return file_path[:idx + 1] if idx >= 0 else ""

def _resolve_rel_md(base_dir, dest):
    if not dest or dest.startswith("/") or "\\" in dest:
        return None
    parts = (base_dir + dest).split("/")
    stack = []
    for seg in parts:
        if not seg or seg == ".":
            continue
        if seg == "..":
            if not stack:
                return None
            stack.pop()
        else:
            stack.append(seg)
    return "/".join(stack) if stack else None

def cairn_verify(files_dict):
    """Checks frontmatter and relative markdown/wiki links across an in-memory tree dict."""
    if type(files_dict) != "dict":
        return {"ok": False, "issues": [{"file": "", "kind": "invalid", "detail": "files_dict must be a dict"}]}
    issues = []
    for fname in sorted(files_dict.keys()):
        raw = files_dict[fname]
        if type(raw) != "string":
            issues.append({"file": str(fname), "kind": "invalid", "detail": "file contents must be a string"})
            continue
        norm = raw.replace("\r\n", "\n")
        meta, _ = _strip_frontmatter(norm)
        if norm.startswith("---\n") and not meta:
            issues.append({"file": fname, "kind": "frontmatter", "detail": "unclosed YAML frontmatter"})
        masked = _mask_markdown_code(raw)
        base_dir = _rel_dir(fname)
        # Check markdown links ](target.md)
        pos = 0
        for _ in range(len(masked)):
            at = masked.find("](", pos)
            if at < 0:
                break
            close = masked.find(")", at + 2)
            if close < 0:
                break
            dest = masked[at + 2:close].strip().split("#")[0].split("?")[0]
            pos = close + 1
            if dest.endswith(".md") and not dest.startswith("http"):
                resolved = _resolve_rel_md(base_dir, dest)
                if resolved == None or resolved not in files_dict:
                    issues.append({"file": fname, "kind": "broken-link", "detail": "missing target " + dest})
        # Check [[wikilinks]]
        wpos = 0
        for _ in range(len(masked)):
            wat = masked.find("[[", wpos)
            if wat < 0:
                break
            wclose = masked.find("]]", wat + 2)
            if wclose < 0:
                break
            target = masked[wat + 2:wclose].strip().split("|")[0].split("#")[0]
            wpos = wclose + 2
            cand = target if target.endswith(".md") else (target + ".md")
            resolved_w = _resolve_rel_md(base_dir, cand)
            if cand not in files_dict and (resolved_w == None or resolved_w not in files_dict):
                issues.append({"file": fname, "kind": "broken-wikilink", "detail": "missing wiki target " + target})
    return {"ok": len(issues) == 0, "issues": issues}

STANDING_CLAIMS = ["i am ", "i'm ", "i always ", "i never ", "i cannot ", "i can't "]
NEG_WORDS = ["broken", "unreliable", "incapable", "fail", "blind", "hopeless", "weak", "defect", "neurotic"]
DATE_WORDS = ["202", "measured", "that day", "once,"]
LICENCE_PREFIXES = ["the check:", "the rule:", "the test:", "fix:", "when:", "note:", "want to ", "i want to ", "i choose to "]

def cairn_self_talk(text):
    """Rule-drift / grading-the-self detector matching tools/cairn/selftalk.go classifications."""
    flags = []
    dated_count = 0
    raw_sentences = text.replace("\n", ". ").split(". ")
    for raw in raw_sentences:
        s = raw.strip()
        if not s:
            continue
        low = s.lower()
        is_licenced = False
        for pref in LICENCE_PREFIXES:
            if pref in low:
                is_licenced = True
                break
        if is_licenced:
            continue
        has_date = False
        for d in DATE_WORDS:
            if d in low:
                has_date = True
                break
        has_claim = False
        for c in STANDING_CLAIMS:
            if c in low:
                has_claim = True
                break
        has_neg = False
        for n in NEG_WORDS:
            if n in low:
                has_neg = True
                break
        if "have no " in low and ("memory" in low or "recall" in low or "ability" in low):
            if has_date:
                dated_count += 1
            else:
                flags.append({"kind": "FORECLOSURE", "sentence": s})
        elif has_claim and has_neg:
            if has_date:
                dated_count += 1
            else:
                flags.append({"kind": "STANDING", "sentence": s})
        elif ("is my weakest" in low or "is my worst" in low or "i'm the worst" in low):
            flags.append({"kind": "RANKING", "sentence": s})
    return {"flagged": len(flags) > 0, "flags": flags, "dated_count": dated_count}

def test_cairn_tool():
    st = {"sessions": {}, "entries": {}, "log": []}
    if valid_entry_id("s1\u0000bad") or valid_entry_id(".ssh") or valid_entry_id("CON.txt"):
        fail("control char, hidden dotfile, or Windows reserved entry id must refuse")
    o1 = cairn_open(st, "s-1", "antigravity", "2026-12-06T10:00:00Z", "manual")
    if o1["outcome"] != "ok":
        fail("open failed")
    st = o1["store"]
    o_dup = cairn_open(st, "s-1", "antigravity", "2026-12-06T10:00:00Z", "manual")
    o_con = cairn_open(st, "s-1", "antigravity", "2026-12-06T10:00:00Z", "immediate")
    if o_dup["changed"] or o_con["outcome"] != "conflict":
        fail("session re-open check failed")

    if cairn_append(st, "s-fresh", "e1", "text", "antigravity", "2026-12-06T10:01:00Z", "bogus")["outcome"] != "refused":
        fail("invalid publish policy on fresh session must refuse, never fallback to manual")
    if cairn_append(st, "s-1", "e2", "   \n\t  ", "antigravity", "2026-12-06T10:01:00Z", "manual")["outcome"] != "refused":
        fail("whitespace-only cairn entry must refuse")

    a1 = cairn_append(st, "s-1", "e1", "first memory note", "antigravity", "2026-12-06T10:01:00Z", "manual")
    if a1["outcome"] != "ok":
        fail("append e1 failed")
    st = a1["store"]
    a_dup = cairn_append(st, "s-1", "e1", "first memory note", "antigravity", "2026-12-06T10:02:00Z", "manual")
    a_over = cairn_append(st, "s-1", "e1", "OVERWRITTEN WORDS", "antigravity", "2026-12-06T10:02:00Z", "manual")
    if not a_dup.get("duplicate", False) or a_over["outcome"] != "conflict":
        fail("append immutability check failed")
    if st["entries"]["s-1/e1"]["text"] != "first memory note":
        fail("append mutated original entry on conflict")

    # BM25 ranking
    hits = cairn_bm25_search({
        "alpha.md": "Post quantum MLKEM key exchange protects SSH and TLS links cleanly.",
        "beta.md": "Baking sourdough bread requires patience and warm oven steam.",
    }, "quantum ssh mlkem")
    if len(hits) != 1 or hits[0]["file"] != "alpha.md":
        fail("BM25 ranking mismatch")

    # Verify links with code masking and relative path normalization/traversal escape refusal
    v_ok = cairn_verify({"README.md": "See [guide](guide.md).\n```\n[fake](missing.md)\n```\n", "sub/a.md": "Up [guide](../guide.md).", "guide.md": "hello"})
    v_bad = cairn_verify({"README.md": "See [broken](missing.md)."})
    v_esc = cairn_verify({"sub/a.md": "Escape [up](../../etc/passwd.md)."})
    v_misplaced = cairn_verify({"sub/a.md": "Wrong dir [root](guide.md).", "guide.md": "hello"})
    if not v_ok["ok"] or v_bad["ok"] or v_esc["ok"] or v_misplaced["ok"]:
        fail("cairn verify failed link/traversal/relative-dir check")

    # self_talk checks
    st_bad = cairn_self_talk("I am always broken and unreliable. Nothing changes.")
    st_ok = cairn_self_talk("2026-12-06: the check: build failed because hash missed; fix: recompute digest.")
    if not st_bad["flagged"] or st_ok["flagged"]:
        fail("self_talk detection mismatch")
    # Regression: unclosed CRLF frontmatter must fail verify; malformed store shapes must refuse without panic
    if cairn_verify({"crlf.md": "---\r\ntitle: unclosed\r\nbody without fence"})["ok"]:
        fail("unclosed CRLF YAML frontmatter must fail cairn_verify")
    if cairn_open({"sessions": "bad", "entries": {}, "log": []}, "s-x", "antigravity", "2026-12-06T10:00:00Z", "manual")["outcome"] != "refused":
        fail("malformed sessions field must refuse cleanly")
    if cairn_receipt("bad", "s-x") != [] or cairn_index({"entries": "bad"}) != []:
        fail("malformed cairn_receipt / cairn_index inputs must return empty list without panic")
