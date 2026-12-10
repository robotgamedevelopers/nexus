// Drives the real SessionTitle (src/session-title.ts) with a seeded random walk and writes its trace as a TLA+ module
// (HarnessNameTraceData.tla) for models/HarnessNameTrace.tla, under which TLC checks that the trace is a behaviour of
// models/HarnessName.tla.
//
//   node dist/test/title-walk.js <seed> <steps> [--faulty-ai-wins | --faulty-partial | --faulty-keep | --faulty-repeat] <out.tla>
//
// The walk plays Claude Code, writing each session's transcript in memory: its title lines (ai-title and custom-title),
// each written in two pieces so that a read can find the file ending in the middle of one, with other lines between
// them (one of them carrying the text -title" that the reader looks for before it parses), some files in a folder that
// is not the one the working directory names (Claude shortens a long one); moving the harness to a new session; the
// driver learning the session, checking (reading in pieces of 5 to 13 bytes, so lines cross pieces), and starting
// again as a new process (a new reader); and the server, which keeps the last name written. After each step it records
// the reader's state in the model's terms: its byte place as the whole title lines before it, plus one when the place
// is inside a title line.
//
// It is a pure function of its arguments: its random numbers come from the seed (splitmix64), never from the clock or
// the OS; the files are bytes in memory.
//
// Each fault replaces one of the reader's own methods: --faulty-ai-wins lets Claude's own title replace a custom one,
// --faulty-partial takes the bytes after the last whole line as a line, --faulty-keep keeps its place and titles across
// a new session, --faulty-repeat writes the name after every check. TLC must reject each one's trace (TraceMatches).

import { writeFileSync } from 'node:fs';

import { SessionTitle, projectFolder, type TitleFiles } from '../src/session-title.js';

class Rng {
    private state: bigint;

    constructor(seed: number) {
        this.state = BigInt(seed);
    }

    private next(): bigint {
        const m = (1n << 64n) - 1n;
        this.state = (this.state + 0x9E3779B97F4A7C15n) & m;
        let z = this.state;
        z = ((z ^ (z >> 30n)) * 0xBF58476D1CE4E5B9n) & m;
        z = ((z ^ (z >> 27n)) * 0x94D049BB133111EBn) & m;
        return z ^ (z >> 31n);
    }

    below(n: number): number {
        return Number(this.next() % BigInt(n));
    }

    pick<T>(items: readonly T[]): T {
        const item = items[this.below(items.length)];
        if (item === undefined) {
            throw new Error('pick from nothing');
        }
        return item;
    }
}

// The model's instance: bounds a long walk does not reach before its steps run out.
const kNames = ['a', 'b', 'c'] as const;
const kMaxEntries = 1000;
const kMaxSessions = 1000;
const kMaxRestarts = 1000;
const kFaults = ['--faulty-ai-wins', '--faulty-partial', '--faulty-keep', '--faulty-repeat'];

const kProjects = '/config/projects';
const kCwd = '/work/the ai';
const kOther = 'a-folder-claude-shortened';

const [seedArg, stepsArg, ...rest] = process.argv.slice(2);
const out = rest[rest.length - 1];
const fault = rest.length === 2 ? rest[0] : undefined;
if (seedArg === undefined || stepsArg === undefined || out === undefined || rest.length > 2
    || (fault !== undefined && !kFaults.includes(fault))) {
    process.stderr.write(`usage: title-walk <seed> <steps> [${kFaults.join(' | ')}] <out.tla>\n`);
    process.exit(2);
}
const rng = new Rng(Number(seedArg));
const steps = Number(stepsArg);

// ---- The files, in memory ----

const files = new Map<string, Buffer>();
const memory: TitleFiles = {
    read(path, from, max) {
        const f = files.get(path);
        if (f === undefined) return undefined;
        return Uint8Array.from(f.subarray(Math.min(from, f.length), Math.min(from + max, f.length)));
    },
    list(dir) {
        const names = new Set<string>();
        for (const path of files.keys()) {
            if (path.startsWith(`${dir}/`)) {
                const name = path.slice(dir.length + 1).split('/')[0];
                if (name !== undefined) names.add(name);
            }
        }
        return [...names].sort();
    },
};

// ---- The faulty readers ----

class AiWins extends SessionTitle {
    protected override take(kind: 'custom' | 'ai', name: string): void {
        super.take(kind, name);
        if (kind === 'ai') this.custom = '';
    }
}

class Partial extends SessionTitle {
    protected override lines(data: Uint8Array): number {
        const used = super.lines(data);
        if (used < data.length) this.line(data.subarray(used));
        return data.length;
    }
}

class Keep extends SessionTitle {
    protected override forget(): void {
        this.path = undefined;
    }
}

class Repeat extends SessionTitle {
    override check(): string | undefined {
        const name = super.check();
        if (name !== undefined) return name;
        return this.title() === '' ? undefined : this.title();
    }
}

function reader(): SessionTitle {
    const chunk = 5 + rng.below(9);
    switch (fault) {
        case '--faulty-ai-wins': return new AiWins(memory, kProjects, kCwd, chunk);
        case '--faulty-partial': return new Partial(memory, kProjects, kCwd, chunk);
        case '--faulty-keep': return new Keep(memory, kProjects, kCwd, chunk);
        case '--faulty-repeat': return new Repeat(memory, kProjects, kCwd, chunk);
        default: return new SessionTitle(memory, kProjects, kCwd, chunk);
    }
}

// ---- Claude, the driver and the server ----

interface Span { start: number; end: number | undefined }     // a title line's bytes; end undefined: still writing
interface Session { id: string; path: string; titles: Span[]; rest: Buffer | undefined }

const sessions: Session[] = [];
function newSession(n: number): Session {
    const id = `0000000${String(n)}-aaaa-4bbb-8ccc-dddddddddddd`.slice(-36);
    const folder = rng.below(4) === 0 ? kOther : projectFolder(kCwd);
    return { id, path: `${kProjects}/${folder}/${id}.jsonl`, titles: [], rest: undefined };
}
sessions.push(newSession(1));
let sess = 1;
let title = reader();
let restarts = 0;
let shown = '';

function current(): Session {
    const s = sessions[sess - 1];
    if (s === undefined) throw new Error('no session');
    return s;
}

function append(s: Session, bytes: Buffer): void {
    files.set(s.path, Buffer.concat([files.get(s.path) ?? Buffer.alloc(0), bytes]));
}

const kFillers = [
    '{"type":"user","message":{"role":"user","content":"hello"}}',
    '{"type":"assistant","message":{"role":"assistant","content":[{"type":"text","text":"a note on my-title\\""}]}}',
    '{"type":"attachment","note":"café — \u{1F600}"}',
    '{"type":"last-prompt","lastPrompt":"name it"}',
];

function fillers(s: Session): void {
    for (let n = rng.below(3); n > 0; n--) append(s, Buffer.from(rng.pick(kFillers) + '\n'));
}

function titleLine(kind: 'ai' | 'custom', name: string): Buffer {
    const padded = rng.below(3) === 0 ? ` ${name} ` : name;      // Claude's title, around which the reader trims
    const line = kind === 'ai'
        ? { type: 'ai-title', aiTitle: padded, sessionId: current().id }
        : { type: 'custom-title', customTitle: padded, sessionId: current().id };
    return Buffer.from(JSON.stringify(line) + '\n');
}

/** The reader's byte place as the model's: the whole title lines before it, plus one inside a title line. */
function place(s: Session | undefined, off: number): number {
    if (s === undefined) return 0;
    let whole = 0;
    let inside = 0;
    for (const t of s.titles) {
        if (t.end !== undefined && t.end <= off) whole++;
        else if (t.start < off) inside = 1;
    }
    return whole + inside;
}

interface Rec { op: string; k: string; n: string; sess: number; dsess: number; off: number; custom: string; ai: string;
                said: string; shown: string; wrote: string[] }
const records: Rec[] = [];

function record(op: string, wrote: string[] = [], k = 'none', n = ''): void {
    const st = title.state();
    const dsess = st.session === '' ? 0 : sessions.findIndex((s) => s.id === st.session) + 1;
    records.push({ op, k, n, sess, dsess, off: place(sessions[dsess - 1], st.off), custom: st.custom, ai: st.ai,
                   said: st.said, shown, wrote });
}

for (let step = 0; step < steps; step++) {
    const s = current();
    const st = title.state();
    const learned = st.session === '' ? 0 : sessions.findIndex((x) => x.id === st.session) + 1;
    const options: [string, () => void][] = [];
    if (s.rest === undefined && s.titles.length < kMaxEntries) {
        options.push(['begin', () => {
            const kind = rng.pick(['ai', 'custom'] as const);
            const name = rng.pick(kNames);
            fillers(s);
            const line = titleLine(kind, name);
            const cut = 1 + rng.below(line.length - 1);     // never the newline: the line is unfinished
            const start = files.get(s.path)?.length ?? 0;
            append(s, line.subarray(0, cut));
            s.rest = line.subarray(cut);
            s.titles.push({ start, end: undefined });
            record('begin', [], kind, name);
        }]);
    }
    if (s.rest !== undefined) {
        const r = s.rest;
        options.push(['finish', () => {
            append(s, r);
            s.rest = undefined;
            const t = s.titles[s.titles.length - 1];
            if (t !== undefined) t.end = files.get(s.path)?.length;
            fillers(s);
            record('finish');
        }]);
    }
    if (s.rest === undefined && sess < kMaxSessions && rng.below(4) === 0) {
        options.push(['switch', () => {
            sess++;
            sessions.push(newSession(sess));
            record('switch');
        }]);
    }
    if (learned !== sess) {
        options.push(['learn', () => {
            title.learn(s.id);
            record('learn');
        }]);
    }
    if (learned !== 0) {
        options.push(['check', () => {
            const name = title.check();
            if (name !== undefined) shown = name;     // the server keeps it (Hub::harnessNamed)
            record('check', name === undefined ? [] : [name]);
        }]);
    }
    if (restarts < kMaxRestarts && rng.below(6) === 0) {
        options.push(['restart', () => {
            restarts++;
            title = reader();
            record('restart');
        }]);
    }
    rng.pick(options)[1]();
}

const tla = (v: string): string => JSON.stringify(v);
const rows = records.map((r) => `    [op |-> ${tla(r.op)}, k |-> ${tla(r.k)}, n |-> ${tla(r.n)}, sess |-> ${String(r.sess)}, ` +
    `dsess |-> ${String(r.dsess)}, off |-> ${String(r.off)}, custom |-> ${tla(r.custom)}, ai |-> ${tla(r.ai)}, ` +
    `said |-> ${tla(r.said)}, shown |-> ${tla(r.shown)}, wrote |-> <<${r.wrote.map(tla).join(', ')}>>]`);
writeFileSync(out, `---------------------- MODULE HarnessNameTraceData ----------------------
\\* Written by drivers/claude/test/title-walk.ts: seed ${seedArg}, ${stepsArg} steps${fault === undefined ? '' : `, ${fault}`}.
TraceNames == {${kNames.map(tla).join(', ')}}
TraceMaxEntries == ${String(kMaxEntries)}
TraceMaxSessions == ${String(kMaxSessions)}
TraceMaxRestarts == ${String(kMaxRestarts)}
Trace == <<
${rows.join(',\n')}
>>
=============================================================================
`);
