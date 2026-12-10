//! Precedence-preserving, line-number-preserving Starlark source rewriter for
//! binary `*` and augmented `*=` (game.md C2).
//!
//! Rewrites `lhs * rhs` -> `nexus_checked_mul(lhs, rhs)` and `lhs *= rhs` ->
//! `lhs = nexus_checked_mul(lhs, (rhs))` so that:
//!   1. starlark-rust's compiler never constant-folds `"x" * 400_000_000` at compile time.
//!   2. Runtime `str * n`, `list * n`, and `tuple * n` check `max_heap_bytes` BEFORE
//!      allocating, preventing 50x RSS overshoot and OOM process aborts (`exit 134`).
//!   3. Unary `*args`, `def f(*, k=1)`, `**kwargs`, comments, strings, and exact
//!      source line numbers are preserved untouched.

#[derive(Clone, Debug, PartialEq, Eq)]
enum TokKind {
    Ident,
    Number,
    Str,
    Op,       // multi- or single-char operator/punct
    Newline,  // '\n'
    Space,    // spaces/tabs/CR or backslash-newline
    Comment,  // # ...
}

#[derive(Clone, Debug)]
struct Tok {
    kind: TokKind,
    text: String,
}

fn is_ident_start(b: u8) -> bool {
    b.is_ascii_alphabetic() || b == b'_'
}

fn is_ident_cont(b: u8) -> bool {
    b.is_ascii_alphanumeric() || b == b'_'
}

fn is_keyword(s: &str) -> bool {
    matches!(
        s,
        "and"
            | "break"
            | "continue"
            | "def"
            | "elif"
            | "else"
            | "for"
            | "if"
            | "in"
            | "lambda"
            | "load"
            | "not"
            | "or"
            | "pass"
            | "return"
    )
}

fn tokenize(src: &str) -> Vec<Tok> {
    let bytes = src.as_bytes();
    let n = bytes.len();
    let mut i = 0usize;
    let mut out = Vec::new();

    while i < n {
        let b = bytes[i];
        if b == b'\n' {
            out.push(Tok { kind: TokKind::Newline, text: "\n".to_owned() });
            i += 1;
            continue;
        }
        if b == b' ' || b == b'\t' || b == b'\r' {
            let start = i;
            while i < n && (bytes[i] == b' ' || bytes[i] == b'\t' || bytes[i] == b'\r') {
                i += 1;
            }
            out.push(Tok { kind: TokKind::Space, text: src[start..i].to_owned() });
            continue;
        }
        if b == b'\\' && i + 1 < n && bytes[i + 1] == b'\n' {
            out.push(Tok { kind: TokKind::Space, text: "\\\n".to_owned() });
            i += 2;
            continue;
        }
        if b == b'#' {
            let start = i;
            while i < n && bytes[i] != b'\n' {
                i += 1;
            }
            out.push(Tok { kind: TokKind::Comment, text: src[start..i].to_owned() });
            continue;
        }
        // Raw/byte string prefix: r"...", r'...', b"...", b'...'
        if (b == b'r' || b == b'R' || b == b'b' || b == b'B')
            && i + 1 < n
            && (bytes[i + 1] == b'"' || bytes[i + 1] == b'\'')
        {
            let start = i;
            let raw = b == b'r' || b == b'R';
            i += 1;
            let q = bytes[i];
            let triple = i + 2 < n && bytes[i + 1] == q && bytes[i + 2] == q;
            i += if triple { 3 } else { 1 };
            while i < n {
                if !raw && bytes[i] == b'\\' && i + 1 < n {
                    i += 2;
                    continue;
                }
                if triple {
                    if i + 2 < n && bytes[i] == q && bytes[i + 1] == q && bytes[i + 2] == q {
                        i += 3;
                        break;
                    }
                    i += 1;
                } else {
                    if bytes[i] == q {
                        i += 1;
                        break;
                    }
                    i += 1;
                }
            }
            out.push(Tok { kind: TokKind::Str, text: src[start..i].to_owned() });
            continue;
        }
        if b == b'"' || b == b'\'' {
            let start = i;
            let q = b;
            let triple = i + 2 < n && bytes[i + 1] == q && bytes[i + 2] == q;
            i += if triple { 3 } else { 1 };
            while i < n {
                if bytes[i] == b'\\' && i + 1 < n {
                    i += 2;
                    continue;
                }
                if triple {
                    if i + 2 < n && bytes[i] == q && bytes[i + 1] == q && bytes[i + 2] == q {
                        i += 3;
                        break;
                    }
                    i += 1;
                } else {
                    if bytes[i] == q {
                        i += 1;
                        break;
                    }
                    i += 1;
                }
            }
            out.push(Tok { kind: TokKind::Str, text: src[start..i].to_owned() });
            continue;
        }
        if is_ident_start(b) {
            let start = i;
            i += 1;
            while i < n && is_ident_cont(bytes[i]) {
                i += 1;
            }
            out.push(Tok { kind: TokKind::Ident, text: src[start..i].to_owned() });
            continue;
        }
        if b.is_ascii_digit() {
            let start = i;
            i += 1;
            while i < n
                && (bytes[i].is_ascii_alphanumeric()
                    || bytes[i] == b'_'
                    || (bytes[i] == b'.' && i + 1 < n && bytes[i + 1].is_ascii_digit()))
            {
                i += 1;
            }
            out.push(Tok { kind: TokKind::Number, text: src[start..i].to_owned() });
            continue;
        }
        // Multi-char operators (ASCII only, safe on UTF-8 boundaries)
        let two = if i + 1 < n && src.is_char_boundary(i + 2) { &src[i..i + 2] } else { "" };
        let three = if i + 2 < n && src.is_char_boundary(i + 3) { &src[i..i + 3] } else { "" };
        if matches!(three, "//=" | "<<=" | ">>=" | "**=") {
            out.push(Tok { kind: TokKind::Op, text: three.to_owned() });
            i += 3;
            continue;
        }
        if matches!(
            two,
            "**" | "//" | "==" | "!=" | "<=" | ">=" | "<<" | ">>" | "+=" | "-=" | "*=" | "/="
                | "%=" | "&=" | "|=" | "^=" | "->"
        ) {
            out.push(Tok { kind: TokKind::Op, text: two.to_owned() });
            i += 2;
            continue;
        }
        let ch = src[i..].chars().next().unwrap();
        let clen = ch.len_utf8();
        out.push(Tok { kind: TokKind::Op, text: src[i..i + clen].to_owned() });
        i += clen;
    }
    out
}

fn is_trivia(t: &Tok, in_brackets: bool) -> bool {
    match t.kind {
        TokKind::Space | TokKind::Comment => true,
        TokKind::Newline => in_brackets,
        _ => false,
    }
}

fn ends_expr(t: &Tok) -> bool {
    match t.kind {
        TokKind::Number | TokKind::Str => true,
        TokKind::Ident => !is_keyword(&t.text),
        TokKind::Op => matches!(t.text.as_str(), ")" | "]" | "}"),
        _ => false,
    }
}

/// Find the start index of the multiplicative LHS operand ending at `end_idx` (inclusive).
fn find_lhs_start(toks: &[Tok], end_idx: usize, in_brackets: bool) -> usize {
    let mut i = end_idx;
    loop {
        // Walk back over postfix atom: (...), [...], {...}, ident, number, str
        match toks[i].kind {
            TokKind::Op if matches!(toks[i].text.as_str(), ")" | "]" | "}") => {
                let close = toks[i].text.as_str();
                let open = match close {
                    ")" => "(",
                    "]" => "[",
                    "}" => "{",
                    _ => unreachable!(),
                };
                let mut depth = 1usize;
                while i > 0 && depth > 0 {
                    i -= 1;
                    if toks[i].kind == TokKind::Op {
                        if toks[i].text == close {
                            depth += 1;
                        } else if toks[i].text == open {
                            depth -= 1;
                        }
                    }
                }
            }
            TokKind::Ident | TokKind::Number | TokKind::Str => {}
            _ => break,
        }

        // Check what precedes this atom (skipping trivia)
        let mut prev = i;
        while prev > 0 && is_trivia(&toks[prev - 1], in_brackets) {
            prev -= 1;
        }
        if prev == 0 {
            break;
        }
        let pt = &toks[prev - 1];
        // Postfix chain: `a.b`, `a[0]`, `a(1)` -> keep extending left
        if pt.kind == TokKind::Op && pt.text == "." {
            let mut before_dot = prev - 1;
            while before_dot > 0 && is_trivia(&toks[before_dot - 1], in_brackets) {
                before_dot -= 1;
            }
            if before_dot > 0 && ends_expr(&toks[before_dot - 1]) {
                i = before_dot - 1;
                continue;
            }
        }
        if toks[i].kind == TokKind::Op
            && matches!(toks[i].text.as_str(), "(" | "[")
            && ends_expr(pt)
        {
            i = prev - 1;
            continue;
        }
        // Unary prefix `-`, `+`, `~`
        if pt.kind == TokKind::Op && matches!(pt.text.as_str(), "-" | "+" | "~") {
            let mut before_u = prev - 1;
            while before_u > 0 && is_trivia(&toks[before_u - 1], in_brackets) {
                before_u -= 1;
            }
            let is_unary = before_u == 0 || !ends_expr(&toks[before_u - 1]);
            if is_unary {
                i = prev - 1;
                continue;
            }
        }
        break;
    }
    i
}

/// Find the end index (inclusive) of the multiplicative RHS operand starting at `start_idx`.
fn find_rhs_end(toks: &[Tok], start_idx: usize, in_brackets: bool) -> usize {
    let n = toks.len();
    let mut i = start_idx;
    // Consume leading unary `+`, `-`, `~`
    while i < n {
        if is_trivia(&toks[i], in_brackets) {
            i += 1;
            continue;
        }
        if toks[i].kind == TokKind::Op && matches!(toks[i].text.as_str(), "+" | "-" | "~") {
            i += 1;
            continue;
        }
        break;
    }
    if i >= n {
        return start_idx;
    }
    // Consume primary atom
    let mut last = i;
    if toks[i].kind == TokKind::Op && matches!(toks[i].text.as_str(), "(" | "[" | "{") {
        let open = toks[i].text.as_str();
        let close = match open {
            "(" => ")",
            "[" => "]",
            "{" => "}",
            _ => unreachable!(),
        };
        let mut depth = 1usize;
        i += 1;
        while i < n && depth > 0 {
            if toks[i].kind == TokKind::Op {
                if toks[i].text == open {
                    depth += 1;
                } else if toks[i].text == close {
                    depth -= 1;
                }
            }
            last = i;
            i += 1;
        }
    } else {
        last = i;
        i += 1;
    }
    // Consume postfix `.attr`, `[idx]`, `(args)`
    loop {
        let mut next = i;
        while next < n && is_trivia(&toks[next], in_brackets) {
            next += 1;
        }
        if next >= n {
            break;
        }
        if toks[next].kind == TokKind::Op && toks[next].text == "." {
            let mut after = next + 1;
            while after < n && is_trivia(&toks[after], in_brackets) {
                after += 1;
            }
            if after < n && toks[after].kind == TokKind::Ident {
                last = after;
                i = after + 1;
                continue;
            }
        }
        if toks[next].kind == TokKind::Op && matches!(toks[next].text.as_str(), "(" | "[") {
            let open = toks[next].text.as_str();
            let close = if open == "(" { ")" } else { "]" };
            let mut depth = 1usize;
            let mut j = next + 1;
            while j < n && depth > 0 {
                if toks[j].kind == TokKind::Op {
                    if toks[j].text == open {
                        depth += 1;
                    } else if toks[j].text == close {
                        depth -= 1;
                    }
                }
                last = j;
                j += 1;
            }
            i = j;
            continue;
        }
        break;
    }
    last
}

/// Rewrite binary `*` and augmented `*=` in Starlark source into `nexus_checked_mul(...)`.
/// Line numbers are preserved 1-to-1.
pub fn rewrite_checked_mul(src: &str) -> String {
    if !src.contains('*') {
        return src.to_owned();
    }
    let mut toks = tokenize(src);

    // Pass 1: rewrite augmented `lhs *= rhs` -> `lhs = nexus_checked_mul(lhs, (rhs))`
    // (only at bracket depth 0, single-statement line).
    let mut idx = 0usize;
    let mut bdepth = 0usize;
    while idx < toks.len() {
        if toks[idx].kind == TokKind::Op {
            match toks[idx].text.as_str() {
                "(" | "[" | "{" => bdepth += 1,
                ")" | "]" | "}" => bdepth = bdepth.saturating_sub(1),
                "*=" if bdepth == 0 => {
                    // Find LHS start (back to start of line or `;`)
                    let mut lhs_end = idx;
                    while lhs_end > 0 && is_trivia(&toks[lhs_end - 1], false) {
                        lhs_end -= 1;
                    }
                    let mut lhs_start = lhs_end;
                    while lhs_start > 0
                        && toks[lhs_start - 1].kind != TokKind::Newline
                        && !(toks[lhs_start - 1].kind == TokKind::Op && toks[lhs_start - 1].text == ";")
                    {
                        lhs_start -= 1;
                    }
                    while lhs_start < lhs_end && is_trivia(&toks[lhs_start], false) {
                        lhs_start += 1;
                    }
                    // Find RHS end (to newline, `;`, or comment at bracket depth 0)
                    let mut rhs_start = idx + 1;
                    while rhs_start < toks.len() && is_trivia(&toks[rhs_start], false) {
                        rhs_start += 1;
                    }
                    let mut rhs_end = rhs_start;
                    let mut rd = 0usize;
                    while rhs_end < toks.len() {
                        if rd == 0
                            && (toks[rhs_end].kind == TokKind::Newline
                                || toks[rhs_end].kind == TokKind::Comment
                                || (toks[rhs_end].kind == TokKind::Op && toks[rhs_end].text == ";"))
                        {
                            break;
                        }
                        if toks[rhs_end].kind == TokKind::Op {
                            match toks[rhs_end].text.as_str() {
                                "(" | "[" | "{" => rd += 1,
                                ")" | "]" | "}" => rd = rd.saturating_sub(1),
                                _ => {}
                            }
                        }
                        rhs_end += 1;
                    }
                    while rhs_end > rhs_start && is_trivia(&toks[rhs_end - 1], false) {
                        rhs_end -= 1;
                    }
                    if lhs_start < lhs_end && rhs_start < rhs_end {
                        let lhs_slice: Vec<Tok> = toks[lhs_start..lhs_end].to_vec();
                        let rhs_slice: Vec<Tok> = toks[rhs_start..rhs_end].to_vec();
                        let mut repl = Vec::with_capacity(lhs_slice.len() * 2 + rhs_slice.len() + 8);
                        repl.extend(lhs_slice.clone());
                        repl.push(Tok { kind: TokKind::Space, text: " ".to_owned() });
                        repl.push(Tok { kind: TokKind::Op, text: "=".to_owned() });
                        repl.push(Tok { kind: TokKind::Space, text: " ".to_owned() });
                        repl.push(Tok { kind: TokKind::Ident, text: "nexus_checked_mul".to_owned() });
                        repl.push(Tok { kind: TokKind::Op, text: "(".to_owned() });
                        repl.extend(lhs_slice);
                        repl.push(Tok { kind: TokKind::Op, text: ",".to_owned() });
                        repl.push(Tok { kind: TokKind::Space, text: " ".to_owned() });
                        repl.push(Tok { kind: TokKind::Op, text: "(".to_owned() });
                        repl.extend(rhs_slice);
                        repl.push(Tok { kind: TokKind::Op, text: ")".to_owned() });
                        repl.push(Tok { kind: TokKind::Op, text: ")".to_owned() });
                        let new_next = lhs_start + repl.len();
                        toks.splice(lhs_start..rhs_end, repl);
                        idx = new_next;
                        continue;
                    }
                }
                _ => {}
            }
        }
        idx += 1;
    }

    // Pass 2: rewrite binary `*` left-to-right into `nexus_checked_mul(lhs, rhs)`.
    // Each rewrite replaces a single `*` token with `,` inside `nexus_checked_mul(..., ...)`
    // so the loop strictly reduces the count of binary `*` tokens.
    let mut i = 0usize;
    let mut depth = 0usize;
    while i < toks.len() {
        if toks[i].kind == TokKind::Op {
            match toks[i].text.as_str() {
                "(" | "[" | "{" => depth += 1,
                ")" | "]" | "}" => depth = depth.saturating_sub(1),
                "*" => {
                    let in_br = depth > 0;
                    let mut p = i;
                    while p > 0 && is_trivia(&toks[p - 1], in_br) {
                        p -= 1;
                    }
                    let mut q = i + 1;
                    while q < toks.len() && is_trivia(&toks[q], in_br) {
                        q += 1;
                    }
                    if p > 0 && q < toks.len() && ends_expr(&toks[p - 1]) {
                        let lhs_start = find_lhs_start(&toks, p - 1, in_br);
                        let rhs_end = find_rhs_end(&toks, q, in_br);
                        // Preserve any trivia between `p` and `q` (especially newlines inside parens)
                        let mid_trivia: Vec<Tok> = toks[p..q]
                            .iter()
                            .filter(|t| t.kind != TokKind::Op)
                            .cloned()
                            .collect();
                        let lhs: Vec<Tok> = toks[lhs_start..p].to_vec();
                        let rhs: Vec<Tok> = toks[q..=rhs_end].to_vec();
                        let mut repl = Vec::with_capacity(lhs.len() + rhs.len() + mid_trivia.len() + 4);
                        repl.push(Tok { kind: TokKind::Ident, text: "nexus_checked_mul".to_owned() });
                        repl.push(Tok { kind: TokKind::Op, text: "(".to_owned() });
                        repl.extend(lhs);
                        repl.push(Tok { kind: TokKind::Op, text: ",".to_owned() });
                        repl.extend(mid_trivia);
                        repl.extend(rhs);
                        repl.push(Tok { kind: TokKind::Op, text: ")".to_owned() });
                        let adv = lhs_start + 2; // re-scan inside rhs if chained `a * b * c`
                        toks.splice(lhs_start..=rhs_end, repl);
                        // Recompute bracket depth from 0..adv
                        depth = 0;
                        for tk in &toks[..adv] {
                            if tk.kind == TokKind::Op {
                                match tk.text.as_str() {
                                    "(" | "[" | "{" => depth += 1,
                                    ")" | "]" | "}" => depth = depth.saturating_sub(1),
                                    _ => {}
                                }
                            }
                        }
                        i = adv;
                        continue;
                    }
                }
                _ => {}
            }
        }
        i += 1;
    }

    let mut out = String::with_capacity(src.len() + 64);
    for t in toks {
        out.push_str(&t.text);
    }
    out
}
