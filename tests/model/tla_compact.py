#!/usr/bin/env python3
"""Writes a walk's trace data module so that each value it holds more than once is written once.

    python3 tests/model/tla_compact.py <module.tla>      rewrites the module in place
    python3 tests/model/tla_compact.py --selftest        the planted cases

A trace check's walk writes the code's whole state at every step (SignInTraceData.tla: 6.8 MB for 800 steps, every
flow's record at every step), and SANY spent 9 of the check's 13 s parsing it. Here each definition's value (records,
tuples, sets, functions built with :> and @@, and parentheses) is read, and every compound value that occurs twice or
more becomes a definition of its own, CompactValue<n> == <its text>, written ahead of its first use, and each
occurrence is that name. TLA+ expands a definition without arguments in place, so the module defines the same values
and a check reads the same trace: the walk's bytes are kept beside it as <module>.tla.walk for a failing check's log.

tests/model/tlc.cmake runs it on every module a walk wrote above 100 kB. A definition it does not read as a value
(an operator with arguments, an expression such as Len(x) + 1, a comment inside a value) is kept as written and named
on stdout; a module whose shape it does not read (a header line it does not know, no ==== end, a name of its own
already there) fails by name. It never guesses at a value.
"""
import os
import re
import sys

PREFIX = "CompactValue"
TOKEN = re.compile(r'\s*(?:(<<|>>|\|->|:>|@@|\.\.|"(?:[^"\\]|\\.)*"|[A-Za-z_][A-Za-z0-9_]*|-?\d+|[()\[\]{},])|(\S))')
DEFINITION = re.compile(r'^([A-Za-z_][A-Za-z0-9_]*)(\([^)]*\))?\s*==\s*(.*)$')
HEADER = re.compile(r'^\s*(-{4,}\s*MODULE\b.*|EXTENDS\b.*|CONSTANTS?\b.*|\\\*.*|)$')


class Unreadable(Exception):
    pass


def tokens(text, where):
    out = []
    for m in TOKEN.finditer(text):
        if m.group(2) is not None:
            raise Unreadable(f"{where}: {m.group(2)!r} is not part of a value this reads")
        if m.group(1) is not None:
            out.append(m.group(1))
    return out


class Parser:
    def __init__(self, toks, where):
        self.t, self.i, self.where = toks, 0, where

    def peek(self):
        return self.t[self.i] if self.i < len(self.t) else None

    def take(self, want=None):
        if self.i >= len(self.t):
            raise Unreadable(f"{self.where}: the value ends early (wanted {want!r})")
        tok = self.t[self.i]
        if want is not None and tok != want:
            raise Unreadable(f"{self.where}: wanted {want!r} at token {self.i}, found {tok!r}")
        self.i += 1
        return tok

    def value(self):
        tok = self.peek()
        if tok == '[':
            self.take('[')
            fields = []
            while self.peek() != ']':
                name = self.take()
                if not re.match(r'^[A-Za-z_][A-Za-z0-9_]*$', name):
                    raise Unreadable(f"{self.where}: a record field named {name!r}")
                self.take('|->')
                fields.append((name, self.expr()))
                if self.peek() != ']':
                    self.take(',')
            self.take(']')
            return ('rec', tuple(fields))
        if tok in ('<<', '{'):
            close = '>>' if tok == '<<' else '}'
            self.take(tok)
            items = []
            while self.peek() != close:
                items.append(self.expr())
                if self.peek() != close:
                    self.take(',')
            self.take(close)
            return ('tup' if tok == '<<' else 'set', tuple(items))
        if tok == '(':
            self.take('(')
            inner = self.expr()
            self.take(')')
            return ('par', inner)
        if tok is None or tok in (']', '>>', '}', ')', ',', '|->', ':>', '@@', '..'):
            raise Unreadable(f"{self.where}: wanted a value at token {self.i}, found {tok!r}")
        return ('atom', self.take())

    # A function built with :> and @@ (TLC's operators), each pair key :> value; or a range, a..b.
    def expr(self):
        v = self.value()
        if self.peek() == '..':
            self.take('..')
            return ('rng', (v, self.value()))
        if self.peek() != ':>':
            return v
        pairs = []
        while True:
            self.take(':>')
            pairs.append((v, self.value()))
            if self.peek() != '@@':
                return ('fcn', tuple(pairs))
            self.take('@@')
            v = self.value()


def children(v):
    kind = v[0]
    if kind == 'rec':
        return [x for _, x in v[1]]
    if kind in ('tup', 'set'):
        return list(v[1])
    if kind == 'par':
        return [v[1]]
    if kind == 'fcn':
        return [x for pair in v[1] for x in pair]
    if kind == 'rng':
        return list(v[1])
    return []


def compact(text, where="module"):
    if PREFIX in text:
        raise Unreadable(f"{where}: already holds the name {PREFIX}, which this writes")
    head, defs, tail, cur = [], [], None, None
    for line in text.split('\n'):
        if tail is not None:
            if line.strip():
                raise Unreadable(f"{where}: text after the module's end: {line[:60]!r}")
            continue
        if line.startswith('===='):
            tail = line
            continue
        m = DEFINITION.match(line)
        if m:
            cur = [m.group(1), m.group(2) or '', m.group(3)]
            defs.append(cur)
        elif cur is None:
            if not HEADER.match(line):
                raise Unreadable(f"{where}: a header line this does not read: {line[:60]!r}")
            head.append(line)
        else:
            cur[2] += '\n' + line
    if tail is None:
        raise Unreadable(f"{where}: no ==== line ends the module")
    # Each definition's value; a definition this does not read as a value (one with arguments, an expression) is
    # kept as written, and named on stdout: it is written once already, and the module's meaning stays the same.
    parsed, kept = [], []
    for name, params, body in defs:
        try:
            if params:
                raise Unreadable(f"{where}: {name}: an operator with arguments")
            p = Parser(tokens(body, f"{where}: {name}"), f"{where}: {name}")
            v = p.expr()
            if p.peek() is not None:
                raise Unreadable(f"{where}: {name}: more after its value: {' '.join(p.t[p.i:p.i + 6])}")
        except Unreadable as e:
            kept.append(str(e))
            parsed.append((name, ('verbatim', f'{name}{params} == {body}')))
            continue
        parsed.append((name, v))

    # How often each compound value occurs: a value's parts are counted once however often it occurs, since a
    # repeated value is written once.
    seen = {}
    stack = [v for _, v in parsed]
    while stack:
        v = stack.pop()
        if v[0] in ('atom', 'verbatim'):
            continue
        if v[0] == 'par' and v[1][0] == 'fcn':
            stack.append(v[1])  # the function is the value (write, below)
            continue
        seen[v] = seen.get(v, 0) + 1
        if seen[v] == 1:
            stack.extend(children(v))

    names, shared = {}, []

    def write(v, top=False):
        if v[0] == 'atom':
            return v[1]
        if v in names:
            return names[v]
        kind = v[0]
        # A function in its parentheses: the function is the value (and writes its own parentheses).
        if kind == 'par' and v[1][0] == 'fcn':
            return write(v[1], top)
        if kind == 'rec':
            s = '[' + ', '.join(f'{k} |-> {write(x)}' for k, x in v[1]) + ']'
        elif kind == 'tup':
            s = '<<' + ', '.join(write(x) for x in v[1]) + '>>'
        elif kind == 'set':
            s = '{' + ', '.join(write(x) for x in v[1]) + '}'
        elif kind == 'par':
            s = '(' + write(v[1]) + ')'
        elif kind == 'rng':
            s = f'{write(v[1][0])}..{write(v[1][1])}'
            if not top:
                s = '(' + s + ')'
        else:
            s = ' @@ '.join(f'{write(k)} :> {write(x)}' for k, x in v[1])
            if not top:
                s = '(' + s + ')'
        if seen[v] > 1 and not top:
            n = f'{PREFIX}{len(shared)}'
            names[v] = n
            shared.append(f'{n} == {s}')
            return n
        return s

    bodies = [v[1] if v[0] == 'verbatim' else f'{name} == {write(v, top=True)}' for name, v in parsed]
    return '\n'.join(head + shared + bodies + [tail]) + '\n', kept


def run(path):
    with open(path) as f:
        text = f.read()
    try:
        out, kept = compact(text, os.path.basename(path))
    except Unreadable as e:
        print(f"tla_compact: {e}", file=sys.stderr)
        return 1
    for reason in kept:
        print(f"tla_compact: kept as written: {reason}")
    os.replace(path, path + '.walk')
    with open(path, 'w') as f:
        f.write(out)
    print(f"tla_compact: {os.path.basename(path)} {len(text)} -> {len(out)} bytes")
    return 0


def selftest():
    failures = 0

    def check(name, ok):
        nonlocal failures
        print(f"tla_compact: {name}: {'as planted' if ok else 'NOT AS PLANTED'}")
        failures += 0 if ok else 1

    def refused(text):
        try:
            compact(text)
        except Unreadable:
            return True
        return False

    def kept(text, written):
        out, why = compact(text)
        return written in out and len(why) == 1

    m = ('---- MODULE D ----\nEXTENDS TLC\nCONSTANTS t1\nX == 3\n'
         'Trace == <<\n  [op |-> "a", f |-> (1 :> [s |-> "x"] @@ 2 :> [s |-> "x"])],\n'
         '  [op |-> "b", f |-> (1 :> [s |-> "x"] @@ 2 :> [s |-> "y"]), t |-> {t1, -2}]\n>>\n====\n')
    out, _ = compact(m)
    check("a repeated record is written once", out.count('[s |-> "x"]') == 1)
    check("its name is defined ahead of its uses", out.index(f'{PREFIX}0 ==') < out.index('Trace =='))
    check("a value seen once stays in place", '[s |-> "y"]' in out and '{t1, -2}' in out)
    check("the header and the end are kept", out.startswith('---- MODULE D ----\nEXTENDS TLC\nCONSTANTS t1\n')
          and out.endswith('====\n'))
    check("a definition of an atom is kept", '\nX == 3\n' in out)
    nested, _ = compact('---- MODULE D ----\nA == <<(1 :> 2 @@ 3 :> 4), (1 :> 2 @@ 3 :> 4)>>\n====\n')
    check("a repeated function keeps its parentheses", f'{PREFIX}0 == (1 :> 2 @@ 3 :> 4)' in nested)
    check("the same module twice reads the same", compact(m)[0] == out)
    ranges, _ = compact('---- MODULE D ----\nI == 0..8\nA == <<1..2, 1..2, [r |-> 1..2]>>\n====\n')
    check("a range reads as a value, and a repeated one is written once",
          '\nI == 0..8\n' in ranges and f'{PREFIX}0 == (1..2)' in ranges and ranges.count('1..2') == 1)
    check("an operator with arguments is kept as written",
          kept('---- MODULE D ----\nF(x) == x\nA == <<[a |-> 1], [a |-> 1]>>\n====\n', '\nF(x) == x\n'))
    check("an expression that is not a value is kept as written",
          kept('---- MODULE D ----\nA == Len(<<1>>) + 2\n====\n', '\nA == Len(<<1>>) + 2\n'))
    check("a comment inside a value is kept as written",
          kept('---- MODULE D ----\nA == <<1, (* two *) 2>>\n====\n', 'A == <<1, (* two *) 2>>'))
    check("a module holding the prefix is refused", refused(f'---- MODULE D ----\nA == <<{PREFIX}1>>\n====\n'))
    check("a module with no end is refused", refused('---- MODULE D ----\nA == 1\n'))
    check("a value that ends early is kept as written (SANY names it)",
          kept('---- MODULE D ----\nA == <<1, 2\n====\n', 'A == <<1, 2'))
    check("a stray token is kept as written (SANY names it)",
          kept('---- MODULE D ----\nA == <<1, 2>> >>\n====\n', 'A == <<1, 2>> >>'))
    return 1 if failures else 0


if __name__ == '__main__':
    if len(sys.argv) == 2 and sys.argv[1] == '--selftest':
        sys.exit(selftest())
    if len(sys.argv) != 2:
        print(__doc__.strip(), file=sys.stderr)
        sys.exit(2)
    sys.exit(run(sys.argv[1]))
