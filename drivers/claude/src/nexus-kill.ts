// No kill by pattern reaches nexus's own processes (2026-12-18). An admin AI cleaned up its own hung clones with
// `pkill -f "git-mas.tailbd3740.ts.net"`; every walled AI's driver carries that host on its command line (its
// --git-host and --ssh-login flags), so the pattern matched them too, and four AIs' drivers (stella twice, emma,
// aurora, johnny) were ended by SIGTERM in the middle of their turns, three minutes before a deploy that was then
// blamed for it. A walled AI's shell cannot signal a driver (its sandbox signals only its own children); an admin AI's
// can, so the rule is a hook, refused before the command runs, with the pids it would have hit and the way to do it
// right: list with pgrep, then kill your own pids.
//
// What is nexus's own: the server (this driver's parent), every process it started (each AI's driver, bus hook,
// service), and everything those started, except what this AI's own harness started (its shells and their children,
// two levels below this driver), which stays the AI's to end. A `pkill`, `killall` or `kill -1` whose pattern would
// select one of them is refused. A command run on another machine (`ssh host pkill ...`) is that machine's business.

import { posix } from 'node:path';

import { simpleCommands } from './roots.js';

/** One process as `ps -axo pid=,ppid=,ucomm=,args=` shows it: ucomm is the name pkill and killall match. */
export interface ProcRow { pid: number; ppid: number; name: string; args: string }

/** The pids of nexus's own processes (see above), given the table, the server's pid and this driver's pid. */
export function nexusOwnPids(table: readonly ProcRow[], server: number, self: number): Set<number> {
    const children = new Map<number, number[]>();
    for (const r of table) {
        const list = children.get(r.ppid);
        if (list) list.push(r.pid); else children.set(r.ppid, [r.pid]);
    }
    // This driver's harness's own children and below are the AI's: they are left out.
    const mine = new Set<number>();
    for (const harness of children.get(self) ?? []) {
        const stack = [...(children.get(harness) ?? [])];
        for (let p = stack.pop(); p !== undefined; p = stack.pop()) {
            if (mine.has(p)) continue;
            mine.add(p);
            stack.push(...(children.get(p) ?? []));
        }
    }
    const own = new Set<number>([server]);
    const stack = [...(children.get(server) ?? [])];
    for (let p = stack.pop(); p !== undefined; p = stack.pop()) {
        if (own.has(p) || mine.has(p)) continue;
        own.add(p);
        stack.push(...(children.get(p) ?? []));
    }
    return own;
}

/** What one pkill, killall or kill would select: a test on a process row, or undefined when it selects by pid only. */
type Selects = (r: ProcRow) => boolean;

function regexOf(pattern: string, ignoreCase: boolean): (s: string) => boolean {
    try {
        const re = new RegExp(pattern, ignoreCase ? 'i' : '');
        return (s) => re.test(s);
    } catch {
        // A pattern JavaScript cannot read (POSIX classes it lacks): taken as text, which errs toward refusing.
        const p = ignoreCase ? pattern.toLowerCase() : pattern;
        return (s) => (ignoreCase ? s.toLowerCase() : s).includes(p);
    }
}

/** pkill's options that take a value (macOS and procps): their value is not the pattern. */
const kPkillValued = new Set(['-F', '-G', '-g', '-J', '-M', '-N', '-P', '-s', '-t', '-U', '-u', '-c', '--signal',
    '--pidfile', '--group', '--pgroup', '--parent', '--session', '--terminal', '--euid', '--uid', '--ns', '--nslist']);

function pkillSelects(words: readonly string[]): Selects | undefined {
    let full = false;
    let ignoreCase = false;
    let exact = false;
    const patterns: string[] = [];
    for (let i = 1; i < words.length; i++) {
        const w = words[i] ?? '';
        if (patterns.length === 0 && w.startsWith('-') && w !== '-') {
            if (w === '--') { patterns.push(...words.slice(i + 1)); break; }
            if (kPkillValued.has(w)) { i++; continue; }
            if (w.startsWith('--')) {
                full = full || w === '--full';
                ignoreCase = ignoreCase || w === '--ignore-case';
                exact = exact || w === '--exact';
                continue;
            }
            // A cluster such as -fi, or a signal such as -9 or -TERM.
            if (/^-[0-9]+$/.test(w) || /^-[A-Z][A-Z0-9]*$/.test(w)) continue;
            for (const c of w.slice(1)) {
                if (c === 'f') full = true;
                else if (c === 'i') ignoreCase = true;
                else if (c === 'x') exact = true;
            }
            continue;
        }
        patterns.push(w);
    }
    if (patterns.length === 0) return undefined;
    const tests = patterns.map((p) => regexOf(exact ? `^(?:${p})$` : p, ignoreCase));
    return (r) => tests.some((t) => t(full ? r.args : r.name));
}

function killallSelects(words: readonly string[]): Selects | undefined {
    let regex = false;
    let ignoreCase = false;
    const names: string[] = [];
    for (let i = 1; i < words.length; i++) {
        const w = words[i] ?? '';
        if (names.length === 0 && w.startsWith('-') && w !== '-') {
            if (w === '--') { names.push(...words.slice(i + 1)); break; }
            if (w === '-u' || w === '-t' || w === '-c') { i++; continue; }
            if (w === '-m') { regex = true; continue; }
            if (w === '-I' || w === '--ignore-case') { ignoreCase = true; continue; }
            if (w === '-r' || w === '--regexp') { regex = true; continue; }
            continue;
        }
        names.push(w);
    }
    if (names.length === 0) return undefined;
    const tests = names.map((n) => regex ? regexOf(n, ignoreCase)
        : (s: string) => ignoreCase ? s.toLowerCase() === n.toLowerCase() : s === n);
    return (r) => tests.some((t) => t(r.name));
}

/**
 * `kill`: its first word that starts with a dash is the signal (`-9`, `-TERM`, `-s TERM`), the rest are pids, a negative
 * one a process group. `kill -TERM -1` selects every process this login may signal. A pid is taken as itself and as
 * the leader of its group.
 */
function killSelects(words: readonly string[]): Selects | undefined {
    let i = 1;
    const first = words[1];
    if (first === '-l' || first === '-L') return undefined;
    if (first === '-s' || first === '-n') i = 3;
    else if (first !== undefined && first !== '--' && first.startsWith('-')) i = 2;
    if (words[i] === '--') i++;
    const pids = words.slice(i).filter((w) => /^-?[0-9]+$/.test(w)).map(Number);
    if (pids.includes(-1)) return () => true;
    if (pids.length === 0) return undefined;
    return (r) => pids.includes(r.pid) || pids.includes(-r.pid);
}

/** The words after a prefix that runs the next word (sudo, env, nice, nohup, command, exec, time, timeout, xargs). */
function commandWords(words: readonly string[]): readonly string[] {
    let i = 0;
    while (i < words.length) {
        const name = posix.basename(words[i] ?? '');
        if (/^(sudo|env|nice|nohup|command|exec|time|xargs)$/.test(name)) {
            i++;
            while (i < words.length && /^-|=/.test(words[i] ?? '')) i++;
            continue;
        }
        if (name === 'timeout') { i += 2; continue; }
        break;
    }
    return words.slice(i);
}

function selectsOf(words: readonly string[]): Selects | undefined {
    const rest = commandWords(words);
    const name = posix.basename(rest[0] ?? '');
    if (name === 'pkill') return pkillSelects(rest);
    if (name === 'killall') return killallSelects(rest);
    if (name === 'kill') return killSelects(rest);
    return undefined;
}

/**
 * Why a shell command is refused because a kill in it would reach nexus's own processes, or undefined. `table` is the
 * process table, read only when the command has a kill; `server` and `self` are the server's and this driver's pids.
 */
export function nexusKillRefusal(command: string, table: () => readonly ProcRow[], server: number, self: number):
    string | undefined {
    const simple = simpleCommands(command);
    // A kill fed by pgrep (`kill $(pgrep -f p)`, `pgrep -f p | xargs kill`): the pgrep selects what the kill ends.
    const fed = simple.some((s) => {
        const rest = commandWords(s.words);
        return posix.basename(rest[0] ?? '') === 'kill' && killSelects(rest) === undefined;
    });
    const kills: { words: readonly string[]; selects: Selects }[] = [];
    for (const s of simple) {
        const rest = commandWords(s.words);
        const selects = fed && posix.basename(rest[0] ?? '') === 'pgrep' ? pkillSelects(rest) : selectsOf(s.words);
        if (selects !== undefined) kills.push({ words: s.words, selects });
    }
    if (kills.length === 0) return undefined;
    const rows = table();
    const own = nexusOwnPids(rows, server, self);
    for (const k of kills) {
        const hit = rows.filter((r) => own.has(r.pid) && k.selects(r));
        if (hit.length === 0) continue;
        const shown = hit.slice(0, 3).map((r) => `${r.pid} (${r.args.slice(0, 80)})`).join(', ');
        return `nexus refuses \`${k.words.join(' ')}\`: it would also end ${hit.length} of nexus's own processes `
            + `(the server, an AI's driver or what it runs), among them ${shown}. A pattern matches every process whose `
            + 'name or command line has it, and drivers carry hosts, paths and accounts on theirs. List yours first with '
            + '`pgrep -fl <pattern>` and kill those pids, or narrow the pattern until it matches only your own.';
    }
    return undefined;
}

/**
 * The process table, from ps (macOS and Linux both have ucomm): two reads, each with its free-text column last, since a
 * name may have spaces in it ("Google Chrome He"). A process that came or went between them is in one read only: the
 * name falls back to the first word of its command line, and one gone has no row.
 */
export function psTable(run: (argv: string[]) => string): ProcRow[] {
    const names = new Map<number, string>();
    for (const line of run(['/bin/ps', '-axo', 'pid=,ucomm=']).split('\n')) {
        const m = /^\s*(\d+) +(.*\S)\s*$/.exec(line);
        if (m) names.set(Number(m[1]), m[2] ?? '');
    }
    const out: ProcRow[] = [];
    for (const line of run(['/bin/ps', '-axo', 'pid=,ppid=,args=']).split('\n')) {
        const m = /^\s*(\d+)\s+(\d+)\s*(.*?)\s*$/.exec(line);
        if (!m) continue;
        const pid = Number(m[1]);
        const args = m[3] ?? '';
        out.push({ pid, ppid: Number(m[2]), name: names.get(pid) ?? posix.basename(args.split(' ')[0] ?? ''), args });
    }
    return out;
}

/** The refusal for a tool call: a shell's command only. */
export function nexusKillToolRefusal(tool: string, input: Record<string, unknown>, table: () => readonly ProcRow[],
    server: number, self: number): string | undefined {
    const command = input['command'];
    if (typeof command !== 'string' || !/^(Bash|Monitor)$|shell|exec/i.test(tool)) return undefined;
    return nexusKillRefusal(command, table, server, self);
}
