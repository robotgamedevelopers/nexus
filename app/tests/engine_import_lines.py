#!/usr/bin/env python3
"""Cuts the import's sources into lines that can be switched off one at a time, for engine_import_lines_test.py. For the tests alone: the
hook is in the copies this writes into the build directory, and in no source the shipped importer is made of.

usage: engine_import_lines.py <repository> <directory for the copies>

Each statement of the import that writes something is a site with a number: an assignment, a push_back, a call that puts a record or a
file, a field handed to a record's writer. With NEXUS_IMPORT_LINE=<number><how> in the environment the copy does not do it as it stands:
  d   it is not done (what stands to its right is still evaluated, so that a reader of v1's bytes stays where it was)
  s   the value the same line had the time before is written in its place: one session's, AI's or account's given to the next
  f   what goes at the end of a list goes at its front
NEXUS_IMPORT_REACHED=<file>: the numbers of the lines that were run are added to it, and as a negative number those run more than once. <directory>/lines.tsv lists the sites.
"""
import os
import re
import sys

HOOK = r'''// Written by engine_import_lines.py: a line of the import switched off, for its tests alone.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <type_traits>
#include <utility>
#include <string>
namespace nxm {
constexpr int kMost = 8192;
struct Reached {
    unsigned char seen[kMost] = {};  // how often, 2 for more
    const char* to = std::getenv("NEXUS_IMPORT_REACHED");
    ~Reached() {
        std::FILE* f = to != nullptr ? std::fopen(to, "a") : nullptr;
        for (int i = 0; f != nullptr && i < kMost; ++i) {
            if (seen[i] != 0) std::fprintf(f, seen[i] > 1 ? "%d\n-%d\n" : "%d\n", i, i);
        }
        if (f != nullptr) std::fclose(f);
    }
};
inline char at(int n) {
    static Reached reached;
    static const char* const s = std::getenv("NEXUS_IMPORT_LINE");
    static const int which = s != nullptr ? std::atoi(s) : 0;
    static const char how = s != nullptr && *s != '\0' ? s[std::char_traits<char>::length(s) - 1] : '\0';
    if (reached.seen[n] < 2) ++reached.seen[n];
    return n == which ? how : '\0';
}
template <int N, class T>
class To {
public:
    explicit To(T& at) : to_(at) {}
    void operator=(T v) { put(std::move(v)); }
    template <class V, class = std::enable_if_t<!std::is_same_v<std::decay_t<V>, T>>>
    void operator=(V&& v) { put(std::forward<V>(v)); }

private:
    template <class V>
    void put(V&& v) {
        const char how = at(N);
        if (how == 'd') return;
        if constexpr (std::is_default_constructible_v<T> && std::is_copy_constructible_v<T> && std::is_copy_assignable_v<T>) {
            if (how == 's') {
                static T last{};
                static bool had = false;
                T now = to_;
                now = std::forward<V>(v);
                to_ = had ? last : now;
                last = now;
                had = true;
                return;
            }
        }
        to_ = std::forward<V>(v);
    }
    T& to_;
};
template <int N, class T>
To<N, T> to(T& at) { return To<N, T>(at); }
template <int N, class C>
class In {
public:
    explicit In(C& c) : c_(c) {}
    void push_back(typename C::value_type v) {
        const char how = at(N);
        if (how == 'd') return;
        if (how == 'f') c_.insert(c_.begin(), std::move(v));
        else c_.push_back(std::move(v));
    }
    template <class... A>
    void emplace_back(A&&... a) { push_back(typename C::value_type(std::forward<A>(a)...)); }

private:
    C& c_;
};
template <int N, class C>
In<N, C> in(C& c) { return In<N, C>(c); }
template <int N, class T>
auto val(T&& v) {
    using D = std::conditional_t<std::is_array_v<std::remove_reference_t<T>>, std::string, std::decay_t<T>>;
    const char how = at(N);
    if (how == 'd') return D{};
    if constexpr (std::is_copy_constructible_v<D> && std::is_copy_assignable_v<D> && std::is_default_constructible_v<D>) {
        if (how == 's') {
            static D last{};
            static bool had = false;
            D now(std::forward<T>(v));
            D out = had ? last : now;
            last = now;
            had = true;
            return out;
        }
    }
    return D(std::forward<T>(v));
}
template <int N, class F>
auto call(F&& f) {
    using R = decltype(f());
    return at(N) == 'd' ? R{} : f();
}
}  // namespace nxm
'''

TOKEN = re.compile(r'''//[^\n]*|/\*.*?\*/|^[ \t]*\#(?:[^\n\\]|\\.|\\\n)*|R"(?P<raw>[^(\s]*)\(.*?\)(?P=raw)"|"(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*'|
    [A-Za-z_]\w*|\d(?:[\w.]|'(?=\w))*|::|->|\+\+|--|<<=|>>=|<=|>=|==|!=|&&|\|\||[-+*/%&|^]=|\S''', re.S | re.M | re.X)
OPEN, SHUT = "([{", ")]}"
WORDS = {"return", "break", "continue", "if", "for", "while", "switch", "case", "using", "const", "static", "auto", "struct", "class", "enum", "goto",
         "throw", "typedef", "constexpr", "template", "delete", "default", "else", "do", "public", "private", "friend", "extern", "try", "catch", "unsigned"}
# A type declared: `V1Entry e;`, `std::map<A, B> x = ...`.
DECLARES = re.compile(r"[A-Za-z_][\w:]*(?:\s*<[^;=]*?>)?(?:::\w+)*(?:\s+const)?[\s&*]+[A-Za-z_]\w*\s*(?:[=;{(\[,]|$)")
# What puts something into v2 and says how it went: where these stand, whatever stands round them.
CALLS = re.compile(r"(?:v2\.write_file|v2\.place|tx\.put|tx\.put_if_version|tx\.erase|tx\.erase_if_version|store\.accept_secret|ledger\.save_meta|ledger\.upsert|"
                   r"drivers::CreditsBook::stage_out|engine::A2ReserveStore\(\*st\)\.save|out->append|file->append|put_v2_records|commit_v2_bus)\(")
# What a record is made of, field by field.
FIELDS = re.compile(r"\.(?:add_u64|add_str|add_bytes)\(|\bw\.(?:u32|u64|str|bytes)\(")
TYPES = re.compile(r"\b(?:V1Ownership|V1Presence|V1BusReceipt|bus::PredecessorServer|bus::NoteAttachment|V2Put|Queued|bus::BoardNote)\{")
# Of the readers of v1's files, those that fill a field of what the import carries; the rest writes v1's form for the tests, or reads
# what the import does not take.
READERS = re.compile(r"get_v1_|replay_v1_|demux_applied_map|parse_v1_(?:store_bytes|notes_text|credits|client_config|kept_drafts|composers|selected_tab|"
                     r"text_scale|server_config|accounts_json|ais_json|tab_layout_json|ui_layer|credentials_json)")


def tokens(text):
    out = []
    for m in TOKEN.finditer(text):
        t = m.group()
        if t.startswith(("//", "/*")) or t.lstrip().startswith("#"):
            continue
        out.append((t, m.start(), m.end()))
    return out


def shut(toks, i):
    """Where the bracket opened at token i is shut."""
    depth = 0
    for j in range(i, len(toks)):
        if toks[j][0] in OPEN:
            depth += 1
        elif toks[j][0] in SHUT:
            depth -= 1
            if depth == 0:
                return j
    raise ValueError("a bracket is not shut")


def statements(text, toks):
    """(first token, its `;`, the function's name) of each statement in a body, those of lambdas too."""
    out, stack = [], [("decl", False, "", -1)]  # what a bracket holds, whether it ends a statement, the function, where it began
    start, opened = 0, {}
    for i, (t, _a, _b) in enumerate(toks):
        kind, _ends, of, _at = stack[-1]
        before = toks[i - 1][0] if i else ""
        if t in "([" and len(t) == 1:
            stack.append(("round", False, of, start))
            opened[len(stack)] = i
        elif t == "{":
            head = [w for w, _x, _y in toks[start:i]]
            sort, ends = "init", False
            opener = None
            if before == ")":
                depth = 0
                for j in range(i - 1, -1, -1):
                    depth += (toks[j][0] in SHUT) - (toks[j][0] in OPEN)
                    if depth == 0:
                        opener = j
                        break
            if kind == "decl":
                if any(w in ("namespace", "struct", "class", "enum") for w in head) and "(" not in head:
                    sort, ends = "decl", True
                elif "(" in head and "=" not in head[:head.index("(")]:
                    sort, ends = "block", True
                    of = head[head.index("(") - 1]
                elif before == "]" or (opener and toks[opener - 1][0] == "]"):
                    sort = "block"
            else:
                arrow = next((j for j in range(i - 1, max(i - 14, 0), -1) if toks[j][0] == "->" and toks[j - 1][0] in (")", "mutable")), None)
                lam = (before == "]" and not re.match(r"[A-Za-z_]\w*$", toks[opened.get("]", 0) - 1][0])) or (opener is not None and toks[opener - 1][0] == "]")
                if lam or before == "mutable" or (arrow is not None and all(re.match(r"[\w:<>*&,]+$", x[0]) for x in toks[arrow + 1:i])):
                    sort = "block"
                elif kind == "block" and (start == i or before in (")", "else", "do", "try")):
                    if any(w in ("struct", "class", "enum") for w in head):
                        sort, ends = "decl", True
                    else:
                        sort, ends = "block", True
                elif kind == "block" and any(w in ("struct", "class", "enum") for w in head):
                    sort, ends = "decl", True
            stack.append((sort, ends, of, start))
            start = i + 1 if sort != "init" else start
        elif t in ")]}" and len(t) == 1:
            sort, ends, _of, was = stack.pop()
            if t == "]":
                opened["]"] = opened.get(len(stack) + 1, 0)
            if t == "}" and sort != "init":
                start = i + 1 if ends else was
            elif t == ")" and stack[-1][0] == "block" and toks[was][0] in ("if", "for", "while", "switch") and sort == "round":
                o = opened[len(stack) + 1]
                if toks[o - 1][0] in ("if", "for", "while", "switch") or (toks[o - 1][0] == "constexpr" and toks[o - 2][0] == "if"):
                    start = i + 1
        elif kind in ("block", "decl"):
            if t == ";":
                if kind == "block" and start < i:
                    out.append((start, i, of))
                start = i + 1
            elif t in ("else", "do") and kind == "block":
                start = i + 1
            elif t == ":" and (toks[start][0] in ("case", "default", "public", "private")):
                start = i + 1
    return out


def sites(name, text):
    """([(position, text to put there)], [(line, function, sort, ways, what stands there)]) of one source."""
    toks, puts, found = tokens(text), [], []
    where = {a: i for i, (_t, a, _b) in enumerate(toks)}
    readers = name in ("v1_parsers.cpp", "v1_json.cpp")
    inside = []

    def site(at, of, sort, ways):
        n = site.first + len(found)
        end = text.find("\n", at)
        found.append((n, text.count("\n", 0, at) + 1, of, sort, ways, " ".join(text[at:end if end > 0 else None].split())[:150]))
        return n

    site.first = sites.next
    for first, last, of in statements(text, toks):
        if readers and not READERS.match(of):
            continue
        inside.append((toks[first][1], toks[last][2], of))
        words = [t for t, _a, _b in toks[first:last]]
        a, b = toks[first][1], toks[last][2]
        if words[0] in WORDS or words[0] == "(" or DECLARES.match(text[a:b]) or words[0].startswith("static_assert"):
            continue
        depth, eq, push = 0, None, None
        for j in range(first, last):
            t = toks[j][0]
            if depth == 0 and t == "=" and eq is None:
                eq = j
            if depth == 0 and t in ("push_back", "emplace_back") and toks[j + 1][0] == "(" and shut(toks, j + 1) == last - 1 and toks[j - 1][0] == ".":
                push = j
            depth += (t in OPEN) - (t in SHUT)
        if eq is not None:
            puts += [(a, "nxm::to<%d>(" % site(a, of, "=", "ds"), 0), (toks[eq - 1][2], ")", 1)]
        elif push is not None:
            puts += [(a, "nxm::in<%d>(" % site(a, of, "list", "df"), 0), (toks[push - 2][2], ")", 1)]
        else:
            puts += [(a, "{ if (nxm::at(%d) != 'd') " % site(a, of, "do", "d"), 0), (b, " }", 1)]
    for m in CALLS.finditer(text):
        of = next((f for x, y, f in reversed(inside) if x <= m.start() < y), None)
        i = where.get(m.end() - 1)
        begins = i is not None and next(k for k in range(i, -1, -1) if toks[k][1] == m.start())
        if readers or i is None or (re.match(r"\w", toks[begins - 1][0]) and toks[begins - 1][0] != "return"):
            continue  # its declaration, not a call
        end = toks[shut(toks, i)][2]
        puts += [(m.start(), "nxm::call<%d>([&]() { return " % site(m.start(), of or "", "put", "d"), 2), (end, "; })", -1)]
    for m in list(FIELDS.finditer(text)) + list(TYPES.finditer(text)):
        of = next((f for x, y, f in reversed(inside) if x <= m.start() < y), None)
        i = where.get(m.end() - 1)
        if of is None or i is None or (readers and not READERS.match(of)):
            continue
        end, depth, begin = shut(toks, i), 0, i + 1
        for j in range(i + 1, end + 1):
            t = toks[j][0]
            if (t == "," and depth == 0) or j == end:
                one = toks[begin][0]
                if begin < j and one not in ("{", "}") and not re.fullmatch(r"[\d'u]+", one):
                    puts += [(toks[begin][1], "nxm::val<%d>(" % site(toks[begin][1], of, "field", "ds"), 3), (toks[j - 1][2], ")", -2)]
                begin = j + 1
            depth += (t in OPEN) - (t in SHUT)
    sites.next += len(found)
    return puts, found


sites.next = 1


def main():
    repository, to = os.path.realpath(sys.argv[1]), sys.argv[2]
    home = os.path.join(repository, "app", "migration")
    names = sorted(n for n in os.listdir(home) if re.fullmatch(r"importer_\w+\.cpp", n)) + ["v1_json.cpp", "v1_parsers.cpp"]
    os.makedirs(to, exist_ok=True)
    rows = []
    for name in names:
        with open(os.path.join(home, name)) as f:
            text = f.read()
        puts, found = sites(name, text)
        rows += [(n, name, line, of, sort, ways, what) for n, line, of, sort, ways, what in found]
        out, at = [], 0
        # At one place: what closes comes before what opens, the inner before the outer.
        for pos, put, _rank in sorted(puts, key=lambda p: (p[0], p[2] >= 0 and not p[1].startswith((")", " }")), p[2])):
            out += [text[at:pos], put]
            at = pos
        text = "".join(out) + text[at:]
        text = re.sub(r'(?m)^(\s*#include )"([^"]+)"', lambda m: m[1] + '"%s"' % (os.path.normpath(os.path.join(home, m[2]))
                                                                             if os.path.exists(os.path.join(home, m[2])) else m[2]), text)
        text = '#include "engine_import_lines.h"\n#line 1 "%s"\n' % os.path.join(home, name) + text
        write(os.path.join(to, name), text)
    write(os.path.join(to, "engine_import_lines.h"), HOOK)
    write(os.path.join(to, "lines.tsv"), "".join("%d\t%s\t%d\t%s\t%s\t%s\t%s\n" % r for r in rows))
    print("%d lines of %d sources" % (len(rows), len(names)))


def write(path, text):
    if not os.path.exists(path) or open(path).read() != text:
        with open(path, "w") as f:
            f.write(text)


if __name__ == "__main__":
    main()
