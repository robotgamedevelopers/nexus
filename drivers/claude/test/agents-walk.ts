// Drives the real Driver's background work (its count of child agents and background tasks, its busy, each turn's
// done) with a seeded random walk over Claude Code's messages and the server's lines, and writes its trace as a TLA+
// module (ClaudeChildAgentsTraceData.tla) for models/ClaudeChildAgentsTrace.tla, under which TLC checks that the trace
// is a behaviour of models/ClaudeChildAgents.tla.
//
//   node dist/test/agents-walk.js <seed> <steps> [--faulty-<fault>] <out.tla>
//
// The walk plays Claude Code as it was measured (2.1.322, the model's header): turns, each begun by a request (status
// "requesting") for the server's prompt or for a result Claude queued, further requests, and the result; agents and
// shells spawned in the foreground or the background, by Claude in a turn or by an agent; ambient tasks, which are no
// activity; tasks finishing (completed, which queues a background task's result for Claude, or stopped), moved to the
// background, given work again (a new run of the same task), and late notifications of an older run; a stop of the
// open turn, which ends every task; and a new harness, by the driver's own path for a verified login whose credential
// changed (the send whose turn starts a new Claude process). It plays the server too: its sends, its stop with no turn
// open while it shows a count or busy (which stops every counted task and Claude's own turn), and its reading of the
// driver's lines one at a time. Each step is one record: the step, its arguments, the driver's counted tasks, whether
// it holds a result queued, its count and busy after it, and the lines it wrote.
//
// It is a pure function of its arguments: its random numbers come from the seed (splitmix64), never from the clock or
// the OS, and it waits only on the event loop's queues (no timer, no process, no network).
//
// The faults: --faulty-all-tasks counts every task, shells in the foreground and ambient tasks too; --faulty-any-run
// ends a task on a notification for any run of it; --faulty-no-clear keeps its tasks across a new harness;
// --faulty-no-busy never writes busy; --faulty-no-shells counts no shell. TLC must reject each one's trace with
// TraceMatches violated: the binding can fail.

import { writeFileSync } from 'node:fs';

import type { SDKMessage } from '@anthropic-ai/claude-agent-sdk';

import { Driver, type Host } from '../src/driver.js';
import { kSubscription, result } from './fake-harness.js';
import { line, settle, TestHost } from './unit/host.js';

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

// The model's instance: three agents, a shell and an ambient task; runs, starts and late notifications bounded so
// that a long walk keeps finding steps (each task's run counts on, and starts go on until MaxWork).
const kAgents = ['a', 'b', 'c'] as const;
const kShells = ['shell'] as const;
const kAmbient = ['memory'] as const;
const kTasks: string[] = [...kAgents, ...kShells, ...kAmbient];
const kMaxRun = 1000;
const kMaxWork = 100000;
const kMaxLate = 100000;
const kFaults = ['--faulty-all-tasks', '--faulty-any-run', '--faulty-no-clear', '--faulty-no-busy', '--faulty-no-shells'];

interface Wire { k: string; n: number }
interface Record { op: string; t: string; b: boolean; known: Map<string, number>; queued: boolean; reported: number; busy: boolean; wrote: Wire[] }

const [seedArg, stepsArg, ...rest] = process.argv.slice(2);
const out = rest[rest.length - 1];
const fault = rest.length === 2 ? rest[0] : undefined;
if (seedArg === undefined || stepsArg === undefined || out === undefined || (fault !== undefined && !kFaults.includes(fault))) {
    process.stderr.write(`usage: agents-walk <seed> <steps> [${kFaults.join(' | ')}] <out.tla>\n`);
    process.exit(2);
}
const rng = new Rng(Number(seedArg));
const steps = Number(stepsArg);

// Claude's answers to the driver: stopTask ends the task (stopped) and interrupt ends the turn, as recorded; each only
// while the walk plays a stop (a new harness closes the old process instead).
let stopping = false;
const host = new TestHost();
host.prepare = (h) => {
    h.account = { ...kSubscription, tokenSource: 'CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR' };
    h.onStopTask = (id) => {
        if (!stopping || !live.has(id)) return;
        h.emit(ended(id, run.get(id) ?? 0, 'stopped'));
        live.delete(id);
        bg.delete(id);
    };
    h.onInterrupt = () => {
        if (stopping && turn) h.emit(result('session-1', { subtype: 'error_during_execution', errors: ['interrupted'] }));
    };
};
let changed = false;
const withCredential: Host = Object.assign(host, {
    refreshCredential: () => Promise.resolve(changed ? 'changed' as const : 'same' as const),
});
const driver = new Driver(withCredential, {
    account: 'personal', cwd: '/work', settingSources: [],
    verified: { email: 'personal@example.test', helper: '/test/helper', claude: '/test/claude' },
});

// The faults, with the driver's own methods replaced.
interface Inner {
    take(m: SDKMessage, replay?: boolean): void;
    launch(resume: string | undefined): void;
    syncBusy(): void;
    children: Map<string, string | undefined>;
    queued: boolean;
    busy: boolean;
}
const inner = driver as unknown as Inner;
const take = inner.take.bind(driver);
const launch = inner.launch.bind(driver);
if (fault === '--faulty-all-tasks') {
    inner.take = (m, replay) => { take(m.type === 'system' && m.subtype === 'task_started' ? { ...m, task_type: 'local_agent', ambient: false } : m, replay); };
} else if (fault === '--faulty-any-run') {
    inner.take = (m, replay) => {
        if (m.type === 'system' && m.subtype === 'task_notification') {
            const anyRun: { run_id?: string } = { ...m };
            delete anyRun.run_id;
            take(anyRun as SDKMessage, replay);
        } else {
            take(m, replay);
        }
    };
} else if (fault === '--faulty-no-clear') {
    inner.launch = (resume) => {
        const kept = new Map(inner.children);
        launch(resume);
        for (const [k, v] of kept) inner.children.set(k, v);
        host.out.splice(0, host.out.length, ...host.out.filter((m) => m.kind !== 'child-agents'));
    };
} else if (fault === '--faulty-no-busy') {
    inner.syncBusy = () => undefined;
} else if (fault === '--faulty-no-shells') {
    inner.take = (m, replay) => {
        if (m.type === 'system' && (m.subtype === 'task_started' || m.subtype === 'task_updated') && m.task_id === 'shell') {
            take(m.subtype === 'task_started' ? { ...m, is_backgrounded: false } : { ...m, patch: {} }, replay);
        } else {
            take(m, replay);
        }
    };
}

// Claude as the model holds it, and the server.
let turn = false as boolean;
let nexus = false as boolean;
let prompt = false as boolean;
let pend = false as boolean;
const live = new Set<string>();
const bg = new Set<string>();
const run = new Map<string, number>(kTasks.map((t) => [t, 0]));
let work = 0;
let late = 0;
let sent = 0;
const dq: Wire[] = [];
let sCount = 0;
let sBusy = false as boolean;
let sOpen = false as boolean;
const records: Record[] = [];
const base = { type: 'system', uuid: '00000000-0000-0000-0000-000000000000', session_id: 'session-1' } as const;

function started(t: string, r: number, background: boolean): SDKMessage {
    const kind = (kShells as readonly string[]).includes(t) ? { task_type: 'local_bash' }
        : { task_type: 'local_agent', subagent_type: 'general-purpose', spawn_depth: 1 };
    return { ...base, subtype: 'task_started', task_id: t, run_id: `r${String(r)}`, description: '', is_backgrounded: background,
        ...kind, ...((kAmbient as readonly string[]).includes(t) ? { ambient: true } : {}) } as SDKMessage;
}

function ended(t: string, r: number, status: 'completed' | 'stopped'): SDKMessage {
    return { ...base, subtype: 'task_notification', task_id: t, run_id: `r${String(r)}`, status, output_file: '', summary: '' } as SDKMessage;
}

const requesting = { ...base, subtype: 'status', status: 'requesting' } as SDKMessage;

async function emit(...messages: SDKMessage[]): Promise<void> {
    host.harness.emit(...messages);
    await settle();
}

/** The lines the driver wrote since the last step, as the model names them. */
function lines(): Wire[] {
    return host.take().flatMap((m): Wire[] => m.kind === 'child-agents' ? [{ k: 'count', n: m.count }]
        : m.kind === 'busy' ? [{ k: 'busy', n: m.busy ? 1 : 0 }] : m.kind === 'done' ? [{ k: 'done', n: 0 }] : []);
}

function record(op: string, t: string, b: boolean, wrote: Wire[]): void {
    dq.push(...wrote);
    const known = new Map<string, number>(kTasks.map((x) => {
        const r = inner.children.get(x);
        return [x, r === undefined ? 0 : Number(r.slice(1))];
    }));
    const counts = wrote.filter((w) => w.k === 'count');
    const last = records[records.length - 1]?.reported ?? 0;
    records.push({ op, t, b, known, queued: inner.queued, reported: counts[counts.length - 1]?.n ?? last, busy: inner.busy, wrote });
}

driver.start();
await settle();
host.take();

const isAmbient = (t: string): boolean => (kAmbient as readonly string[]).includes(t);
const starter = (): boolean => turn || kAgents.some((a) => live.has(a));
for (let i = 0; i < steps; i++) {
    const options: [string, () => Promise<void>][] = [];
    // The server's send, when it has no turn open (never while Claude runs a turn of its own: a send that crosses one
    // is the wake's business, models/ClaudeDriver.tla).
    if (!sOpen && !nexus && !turn) {
        options.push(['send', async () => {
            sent++;
            nexus = true;
            prompt = true;
            sOpen = true;
            driver.feed(line({ kind: 'send', turn: sent, prompt: 'go on' }));
            await settle();
            record('send', 'none', false, lines());
        }]);
        // A new harness: this send's turn finds the verified credential changed and starts a new Claude process; the
        // old one ends with every task in it, its background commands stopped first.
        options.push(['relaunch', async () => {
            sent++;
            nexus = true;
            prompt = true;
            sOpen = true;
            changed = true;
            driver.feed(line({ kind: 'send', turn: sent, prompt: 'go on' }));
            record('send', 'none', false, lines());
            await settle();
            changed = false;
            live.clear();
            bg.clear();
            pend = false;
            record('relaunch', 'none', false, lines());
        }]);
    }
    if (!turn && (prompt || pend)) {
        options.push(['begin', async () => {
            turn = true;
            prompt = false;
            pend = false;
            await emit(requesting);
            record('begin', 'none', false, lines());
        }]);
    }
    if (turn && pend) {
        options.push(['request', async () => {
            pend = false;
            await emit(requesting);
            record('request', 'none', false, lines());
        }]);
    }
    if (turn && [...live].every((t) => bg.has(t))) {
        options.push(['turn-end', async () => {
            turn = false;
            if (nexus && !prompt) nexus = false;
            await emit(result('session-1'));
            record('turn-end', 'none', false, lines());
        }]);
    }
    if (nexus && turn) {
        options.push(['interrupt', async () => {
            driver.feed(line({ kind: 'stop', turn: sent }));
            await settle();
            const ends = [...live].map((t) => ended(t, run.get(t) ?? 0, 'stopped'));
            turn = false;
            nexus = false;
            prompt = false;
            live.clear();
            bg.clear();
            await emit(...ends, result('session-1', { subtype: 'error_during_execution', errors: ['interrupted'] }));
            record('interrupt', 'none', false, lines());
        }]);
    }
    if (!sOpen && !nexus && sent > 0 && (sCount !== 0 || sBusy)) {
        options.push(['stop-idle', async () => {
            // Claude stops what the driver asks (stopTask, interrupt), and with them what they ran.
            stopping = true;
            driver.feed(line({ kind: 'stop', turn: sent }));
            const rest = [...live].filter((t) => !isAmbient(t));
            for (const t of rest) live.delete(t);
            bg.forEach((t) => { if (!live.has(t)) bg.delete(t); });
            await emit(...rest.map((t) => ended(t, run.get(t) ?? 0, 'stopped')));
            stopping = false;
            turn = false;
            record('stop-idle', 'none', false, lines());
        }]);
    }
    for (const t of kTasks) {
        if (starter() && !live.has(t) && run.get(t) === 0 && work < kMaxWork) {
            for (const b of [false, true]) {
                options.push(['spawn', async () => {
                    live.add(t);
                    if (b) bg.add(t); else bg.delete(t);
                    run.set(t, 1);
                    work++;
                    await emit(started(t, 1, b));
                    record('spawn', t, b, lines());
                }]);
            }
        }
        const r = run.get(t) ?? 0;
        const agent = (kAgents as readonly string[]).includes(t);
        if (starter() && (agent || (kShells as readonly string[]).includes(t)) && !live.has(t) && r >= 1 && r < kMaxRun && work < kMaxWork) {
            for (const b of agent ? [true] : [false, true]) {
                options.push(['resume', async () => {
                    live.add(t);
                    if (b) bg.add(t); else bg.delete(t);
                    run.set(t, r + 1);
                    work++;
                    await emit(started(t, r + 1, b));
                    record('resume', t, b, lines());
                }]);
            }
        }
        if (live.has(t) && !bg.has(t)) {
            options.push(['background', async () => {
                bg.add(t);
                await emit({ ...base, subtype: 'task_updated', task_id: t, run_id: `r${String(r)}`, patch: { is_backgrounded: true } } as SDKMessage);
                record('background', t, false, lines());
            }]);
        }
        if (live.has(t)) {
            for (const wakes of [true, false]) {
                options.push(['finish', async () => {
                    if (wakes && bg.has(t) && !isAmbient(t)) pend = true;
                    live.delete(t);
                    bg.delete(t);
                    await emit(ended(t, r, wakes ? 'completed' : 'stopped'));
                    record('finish', t, wakes, lines());
                }]);
            }
        }
        if (r >= 2 && late < kMaxLate && rng.below(3) === 0) {
            options.push(['late', async () => {
                late++;
                await emit(ended(t, r - 1, 'completed'));
                record('late', t, false, lines());
            }]);
        }
    }
    if (dq.length > 0) {
        options.push(['serve', () => {
            const l = dq.shift();
            if (l?.k === 'count') sCount = l.n;
            else if (l?.k === 'busy') sBusy = l.n === 1;
            else if (l?.k === 'done') sOpen = false;
            record('serve', 'none', false, []);
            return Promise.resolve();
        }]);
    }
    // A kind of step, then one of that kind: each kind as likely as another, however many tasks offer it.
    const kind = rng.pick([...new Set(options.map(([k]) => k))]);
    await rng.pick(options.filter(([k]) => k === kind))[1]();
}
if (host.exitCode !== undefined) {
    throw new Error(`the driver exited (${String(host.exitCode)}): ${JSON.stringify(host.out)}`);
}

const tla = (v: string): string => JSON.stringify(v);
const fn = (m: Map<string, number>): string => `[${[...m].map(([k, v]) => `${k} |-> ${String(v)}`).join(', ')}]`;
const bool = (b: boolean): string => b ? 'TRUE' : 'FALSE';
const wire = (w: Wire[]): string => `<<${w.map((x) => `[k |-> ${tla(x.k)}, n |-> ${String(x.n)}]`).join(', ')}>>`;
const rows = records.map((r) => `    [op |-> ${tla(r.op)}, t |-> ${tla(r.t)}, b |-> ${bool(r.b)}, known |-> ${fn(r.known)}, ` +
    `queued |-> ${bool(r.queued)}, reported |-> ${String(r.reported)}, busy |-> ${bool(r.busy)}, wrote |-> ${wire(r.wrote)}]`);
writeFileSync(out, `---------------------- MODULE ClaudeChildAgentsTraceData ----------------------
\\* Written by drivers/claude/test/agents-walk.ts: seed ${seedArg}, ${stepsArg} steps${fault === undefined ? '' : `, ${fault}`}.
TraceAgents == {${kAgents.map(tla).join(', ')}}
TraceShells == {${kShells.map(tla).join(', ')}}
TraceAmbient == {${kAmbient.map(tla).join(', ')}}
TraceMaxRun == ${String(kMaxRun)}
TraceMaxWork == ${String(kMaxWork)}
TraceMaxLate == ${String(kMaxLate)}
Trace == <<
${rows.join(',\n')}
>>
=============================================================================
`);
