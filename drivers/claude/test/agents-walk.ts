// Drives the real Driver's child-agent count with a seeded random walk over Claude Code's task messages, and writes
// its trace as a TLA+ module (ClaudeChildAgentsTraceData.tla) for models/ClaudeChildAgentsTrace.tla, under which TLC
// checks that the trace is a behaviour of models/ClaudeChildAgents.tla.
//
//   node dist/test/agents-walk.js <seed> <steps> [--faulty-all-tasks | --faulty-any-run | --faulty-no-clear] <out.tla>
//
// The walk plays Claude Code as it was measured (2.1.322, the model's header): the parent's turns; agents spawned in
// the foreground or the background, by the parent or by an agent; shells and ambient tasks, which are tasks but no
// agents; agents finishing, moved to the background, given work again (a new run of the same task), and late
// notifications of an older run; a stop of the parent, which ends every task; and a new harness, by the driver's own
// path for a verified login whose credential changed (its next turn starts a new Claude process). It plays the server
// too, reading the driver's lines one at a time. Each step is one record: the step, its arguments, the driver's
// counted tasks and its count after it, and the counts it wrote.
//
// It is a pure function of its arguments: its random numbers come from the seed (splitmix64), never from the clock or
// the OS, and it waits only on the event loop's queues (no timer, no process, no network).
//
// --faulty-all-tasks walks a driver that counts every task, shells and ambient tasks too; --faulty-any-run one that
// ends a task on a notification for any run of it; --faulty-no-clear one that keeps its tasks across a new harness.
// TLC must reject each one's trace with TraceMatches violated: the binding can fail.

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
const kOthers = ['shell', 'memory'] as const;
const kTasks = [...kAgents, ...kOthers];
const kMaxRun = 1000;
const kMaxWork = 100000;
const kMaxLate = 100000;

interface Record { op: string; t: string; b: boolean; known: Map<string, number>; reported: number; wrote: number[] }

const [seedArg, stepsArg, ...rest] = process.argv.slice(2);
const out = rest[rest.length - 1];
const fault = rest.length === 2 ? rest[0] : undefined;
if (seedArg === undefined || stepsArg === undefined || out === undefined ||
    (fault !== undefined && !['--faulty-all-tasks', '--faulty-any-run', '--faulty-no-clear'].includes(fault))) {
    process.stderr.write('usage: agents-walk <seed> <steps> [--faulty-all-tasks | --faulty-any-run | --faulty-no-clear] <out.tla>\n');
    process.exit(2);
}
const rng = new Rng(Number(seedArg));
const steps = Number(stepsArg);

const host = new TestHost();
host.prepare = (h) => { h.account = { ...kSubscription, tokenSource: 'CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR' }; };
let changed = false;
const withCredential: Host = Object.assign(host, {
    refreshCredential: () => Promise.resolve(changed ? 'changed' as const : 'same' as const),
});
const driver = new Driver(withCredential, {
    account: 'personal', cwd: '/work', settingSources: [],
    verified: { email: 'personal@example.test', helper: '/test/helper', claude: '/test/claude' },
});

// The faults, with the driver's own methods replaced.
interface Inner { take(m: SDKMessage): void; launch(resume: string | undefined): void; children: Map<string, string | undefined> }
const inner = driver as unknown as Inner;
const take = inner.take.bind(driver);
const launch = inner.launch.bind(driver);
if (fault === '--faulty-all-tasks') {
    inner.take = (m) => { take(m.type === 'system' && m.subtype === 'task_started' ? { ...m, task_type: 'local_agent', ambient: false } : m); };
} else if (fault === '--faulty-any-run') {
    inner.take = (m) => {
        if (m.type === 'system' && m.subtype === 'task_notification') {
            const anyRun: { run_id?: string } = { ...m };
            delete anyRun.run_id;
            take(anyRun as SDKMessage);
        } else {
            take(m);
        }
    };
} else if (fault === '--faulty-no-clear') {
    inner.launch = (resume) => {
        const kept = new Map(inner.children);
        launch(resume);
        for (const [k, v] of kept) inner.children.set(k, v);
        host.out.splice(0, host.out.length, ...host.out.filter((m) => m.kind !== 'child-agents'));
    };
}

// The harness as the model holds it.
let turn = false as boolean;
const live = new Set<string>();
const bg = new Set<string>();
const run = new Map<string, number>(kTasks.map((t) => [t, 0]));
let work = 0;
let late = 0;
let sent = 0;
const dq: number[] = [];
const records: Record[] = [];
const base = { type: 'system', uuid: '00000000-0000-0000-0000-000000000000', session_id: 'session-1' } as const;

function started(t: string, r: number, background: boolean): SDKMessage {
    const kind = t === 'shell' ? { task_type: 'local_bash' } : { task_type: 'local_agent', subagent_type: 'general-purpose', spawn_depth: 1 };
    return { ...base, subtype: 'task_started', task_id: t, run_id: `r${String(r)}`, description: '', is_backgrounded: background,
        ...kind, ...(t === 'memory' ? { ambient: true } : {}) } as SDKMessage;
}

function ended(t: string, r: number, status: 'completed' | 'stopped'): SDKMessage {
    return { ...base, subtype: 'task_notification', task_id: t, run_id: `r${String(r)}`, status, output_file: '', summary: '' } as SDKMessage;
}

async function emit(...messages: SDKMessage[]): Promise<void> {
    host.harness.emit(...messages);
    await settle();
}

function counts(): number[] {
    return host.take().flatMap((m) => m.kind === 'child-agents' ? [m.count] : []);
}

function record(op: string, t: string, b: boolean, wrote: number[]): void {
    dq.push(...wrote);
    const known = new Map<string, number>(kTasks.map((x) => {
        const r = inner.children.get(x);
        return [x, r === undefined ? 0 : Number(r.slice(1))];
    }));
    const last = records[records.length - 1]?.reported ?? 0;
    records.push({ op, t, b, known, reported: wrote[wrote.length - 1] ?? last, wrote });
}

driver.start();
await settle();
host.take();

const starter = (): boolean => turn || kAgents.some((a) => live.has(a));
for (let i = 0; i < steps; i++) {
    const options: (() => Promise<void>)[] = [];
    if (!turn) options.push(() => { turn = true; record('begin', 'none', false, []); return Promise.resolve(); });
    if (turn && [...live].every((t) => bg.has(t))) options.push(() => { turn = false; record('turn-end', 'none', false, []); return Promise.resolve(); });
    if (turn) {
        options.push(async () => {
            const ends = [...live].map((t) => ended(t, run.get(t) ?? 0, 'stopped'));
            turn = false;
            live.clear();
            bg.clear();
            await emit(...ends);
            record('interrupt', 'none', false, counts());
        });
    }
    for (const t of kTasks) {
        if (starter() && !live.has(t) && run.get(t) === 0 && work < kMaxWork) {
            for (const b of [false, true]) {
                options.push(async () => {
                    live.add(t);
                    if (b) bg.add(t); else bg.delete(t);
                    run.set(t, 1);
                    work++;
                    await emit(started(t, 1, b));
                    record('spawn', t, b, counts());
                });
            }
        }
        const r = run.get(t) ?? 0;
        if (starter() && (kAgents as readonly string[]).includes(t) && !live.has(t) && r >= 1 && r < kMaxRun && work < kMaxWork) {
            options.push(async () => {
                live.add(t);
                bg.add(t);
                run.set(t, r + 1);
                work++;
                await emit(started(t, r + 1, true));
                record('resume', t, true, counts());
            });
        }
        if (live.has(t) && !bg.has(t)) {
            options.push(async () => {
                bg.add(t);
                await emit({ ...base, subtype: 'task_updated', task_id: t, run_id: `r${String(r)}`, patch: { is_backgrounded: true } } as SDKMessage);
                record('background', t, true, counts());
            });
        }
        if (live.has(t)) {
            options.push(async () => {
                live.delete(t);
                bg.delete(t);
                await emit(ended(t, r, 'completed'));
                record('finish', t, false, counts());
            });
        }
        if (r >= 2 && late < kMaxLate) {
            options.push(async () => {
                late++;
                await emit(ended(t, r - 1, 'completed'));
                record('late', t, false, counts());
            });
        }
    }
    // A new harness: the driver's next turn finds its verified credential changed and starts a new Claude process;
    // the old one ends with every task in it, and reports nothing more. The turn is then answered and done.
    options.push(async () => {
        changed = true;
        sent++;
        driver.feed(line({ kind: 'send', turn: sent, prompt: 'go on' }));
        await settle();
        changed = false;
        live.clear();
        bg.clear();
        const wrote = counts();
        await emit(result('session-1'));
        record('relaunch', 'none', false, [...wrote, ...counts()]);
    });
    if (dq.length > 0) {
        options.push(() => {
            dq.shift();
            record('serve', 'none', false, []);
            return Promise.resolve();
        });
    }
    await rng.pick(options)();
}
if (host.exitCode !== undefined) {
    throw new Error(`the driver exited (${String(host.exitCode)}): ${JSON.stringify(host.out)}`);
}

const tla = (v: string): string => JSON.stringify(v);
const fn = (m: Map<string, number>): string => `[${[...m].map(([k, v]) => `${k} |-> ${String(v)}`).join(', ')}]`;
const lines = records.map((r) => `    [op |-> ${tla(r.op)}, t |-> ${tla(r.t)}, b |-> ${r.b ? 'TRUE' : 'FALSE'}, known |-> ${fn(r.known)}, ` +
    `reported |-> ${String(r.reported)}, wrote |-> <<${r.wrote.join(', ')}>>]`);
writeFileSync(out, `---------------------- MODULE ClaudeChildAgentsTraceData ----------------------
\\* Written by drivers/claude/test/agents-walk.ts: seed ${seedArg}, ${stepsArg} steps${fault === undefined ? '' : `, ${fault}`}.
TraceAgents == {${kAgents.map(tla).join(', ')}}
TraceOthers == {${kOthers.map(tla).join(', ')}}
TraceMaxRun == ${String(kMaxRun)}
TraceMaxWork == ${String(kMaxWork)}
TraceMaxLate == ${String(kMaxLate)}
Trace == <<
${lines.join(',\n')}
>>
=============================================================================
`);
