// Drives the real Driver with a seeded random walk over the scripted query and writes its traces as a TLA+ module
// (ClaudeDriverTraceData.tla) for models/ClaudeDriverTrace.tla, under which TLC checks that each trace is a behaviour
// of models/ClaudeDriver.tla.
//
//   node dist/test/walk.js <seed> <steps> [--faulty-settings | --faulty-refusal | --faulty-latch | --faulty-secret | --faulty-bus] <out.tla>
//
// The walk plays the server (its features before the first send; sends, each after the last turn's done; stops for any
// turn; settings; secret answers, including late ones for stopped turns; the end of input) and the query (the
// credential check's answer, reading prompts or holding them, settings and interrupts answered late, text, tools,
// nexus_ask_secret and nexus_bus_send calls, at any time, so also from a turn Claude began itself, and the server's
// bus-result answers; an assistant's error, results, refusals, the stream failing, a --resume id it does not know).
// Each driver's life is one trace; when a driver exits, the next life starts, with or without a --resume id.
//
// It is a pure function of its arguments: its random numbers come from the seed (splitmix64), never from the clock
// or the OS, and it waits only on the event loop's queues (no timer, no process, no network).
//
// --faulty-settings walks a driver whose stop drops the settings of a turn stopped before it began;
// --faulty-refusal one whose refusal leaves an open text block unended before its done; --faulty-latch one that keeps
// a stop that found its turn not open and stops the next turn with it; --faulty-secret one that writes ask-secret even
// when no server line named "secrets"; --faulty-bus one that writes bus-send while the open turn is being stopped.
// TLC must reject each one's traces; that is the negative check that shows the binding can fail.

import type { AccountInfo, EffortLevel, SDKControlInterruptResponse } from '@anthropic-ai/claude-agent-sdk';

import { Driver, type DriverState, type HarnessStart, type Host, type StepArgs } from '../src/driver.js';
import type { DriverMessage } from '../src/protocol.js';
import { assistant, blockStop, init, kSubscription, openText, rateLimit, result, toolUse, FakeHarness } from './fake-harness.js';
import { Trace, writeTraceModule } from './trace.js';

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

    /** True `percent` times in a hundred. */
    chance(percent: number): boolean {
        return this.below(100) < percent;
    }

    pick<T>(items: readonly T[]): T {
        const item = items[this.below(items.length)];
        if (item === undefined) {
            throw new Error('pick from nothing');
        }
        return item;
    }
}

interface Deferred<T> {
    resolve: (v: T) => void;
    reject: (e: Error) => void;
}

function deferred<T>(into: Deferred<T>[]): Promise<T> {
    return new Promise<T>((resolve, reject) => { into.push({ resolve, reject }); });
}

const kLost = 'No conversation found with session ID';

/** A query whose every answer the walk gives when it chooses. */
class Query extends FakeHarness {
    readonly checks: Deferred<AccountInfo>[] = [];
    readonly interrupts: Deferred<SDKControlInterruptResponse | undefined>[] = [];
    readonly applies: Deferred<undefined>[] = [];
    readonly session: string;
    asking = 0;

    constructor(start: HarnessStart) {
        super(start);
        this.session = start.sessionId ?? start.resume ?? '';
        this.accountInfo = () => deferred(this.checks);
        this.interrupt = () => { this.calls.push('interrupt'); return deferred(this.interrupts); };
        this.setModel = (model) => { this.calls.push(`model ${model ?? ''}`); return deferred(this.applies); };
        this.applyFlagSettings = (s) => { this.calls.push(`effort ${String(s.effortLevel)}`); return deferred(this.applies); };
    }

    callAskSecret(account: string, what: string, why: string): void {
        this.asking++;
        void this.start.askSecret(account, what, why).finally(() => {
            this.asking--;
        });
    }

    /** nexus_bus_send, from the turn the server sent or from one Claude began itself with no Nexus turn open. */
    callBusSend(): void {
        void this.start.sendMail?.({ to: 'emma', subject: 'walk', body: 'hello' });
    }
}

class WalkHost implements Host {
    readonly trace = new Trace();
    readonly queries: Query[] = [];
    readonly asks: number[] = [];
    /** The bus-sends written and not yet answered: their nonces. */
    readonly mail: string[] = [];
    exited = false;
    serverSent = false;
    sentAny = false;
    /** The turns the server has sent and has not yet seen the done of: at most one. */
    awaiting = 0;
    /** The driver wrote a wake that no send has answered yet. */
    woke = false;
    private ids = 0;
    hold = false;
    /** The bus events' own random numbers (event). */
    bus = new Rng(0);
    /** Paid extra usage's own random numbers (event). */
    extra = new Rng(0);

    write(line: string): void {
        const m = JSON.parse(line) as DriverMessage;
        if (m.kind === 'done' && m.turn === this.awaiting) {
            this.awaiting = 0;
        } else if (m.kind === 'ask-secret') {
            this.asks.push(m.ask);
        } else if (m.kind === 'bus-send') {
            this.mail.push(m.nonce);
        } else if (m.kind === 'wake') {
            this.woke = true;
        }
        this.trace.wrote(m);
    }

    log(): void {
        // the walk does not read the driver's log
    }

    exit(): void {
        this.exited = true;
    }

    startHarness(start: HarnessStart): Query {
        const q = new Query(start);
        q.holdPrompts = this.hold;
        this.queries.push(q);
        return q;
    }

    newSessionId(): string {
        this.ids++;
        return `walk-${String(this.ids)}`;
    }

    step(op: string, args: StepArgs, state: DriverState): void {
        this.trace.step(op, args, state);
    }

    get query(): Query {
        const q = this.queries[this.queries.length - 1];
        if (q === undefined) {
            throw new Error('no query started');
        }
        return q;
    }
}

/** Lets every promise and pending callback run: no clock, only the event loop's queues. */
async function settle(): Promise<void> {
    for (let i = 0; i < 8; i++) {
        await new Promise<void>((resolve) => { setImmediate(resolve); });
    }
}

function line(m: object): Uint8Array {
    return Buffer.from(JSON.stringify(m) + '\n');
}

// ---- Faults: the driver's own methods replaced, as a bug in them would be ----

type Method = (this: unknown, ...args: unknown[]) => unknown;

function method(name: string): Method {
    const m = (Driver.prototype as unknown as Record<string, unknown>)[name];
    if (typeof m !== 'function') {
        throw new Error(`Driver has no method ${name}`);
    }
    return m as Method;
}

function replace(name: string, m: Method): void {
    (Driver.prototype as unknown as Record<string, unknown>)[name] = m;
}

interface OpenTurn {
    open?: { turn: number; pushed: boolean; stopping: boolean; textOpen: boolean; held: string };
    secrets?: boolean;
    write?: (m: DriverMessage) => void;
}

function fault(name: string): void {
    switch (name) {
        case 'settings':
            replace('restore', () => undefined);
            return;
        case 'refusal': {
            const refuse = method('refuseCredential');
            replace('refuseCredential', function (this: unknown, ...args: unknown[]) {
                const t = (this as OpenTurn).open;
                if (t !== undefined) {
                    t.textOpen = false;
                    t.held = '';
                }
                return refuse.apply(this, args);
            });
            return;
        }
        case 'latch': {
            const stop = method('stop');
            const send = method('send');
            let latched = 0;
            replace('stop', function (this: unknown, ...args: unknown[]) {
                if ((this as OpenTurn).open?.turn !== args[0]) {
                    latched = args[0] as number;
                }
                return stop.apply(this, args);
            });
            replace('send', function (this: unknown, ...args: unknown[]) {
                const r = send.apply(this, args);
                if (latched !== 0) {
                    latched = 0;
                    stop.call(this, args[0]);
                }
                return r;
            });
            return;
        }
        case 'secret': {
            // Writes ask-secret even when no server line named "secrets".
            const askSecret = method('askSecret');
            replace('askSecret', function (this: unknown, ...args: unknown[]) {
                const d = this as OpenTurn;
                if (d.secrets === false && d.open?.pushed === true && !d.open.stopping && args[1] !== '') {
                    d.write?.({ kind: 'ask-secret', ask: 1, account: String(args[1]), what: String(args[2]), why: '' });
                }
                return askSecret.apply(this, args);
            });
            return;
        }
        case 'bus': {
            // Writes bus-send while the open turn is being stopped.
            const sendMail = method('sendMail');
            replace('sendMail', function (this: unknown, ...args: unknown[]) {
                const d = this as OpenTurn & { nativeBus?: boolean; lastTurn?: number };
                if (d.open?.stopping === true && d.nativeBus === true && (d.lastTurn ?? 0) > 0) {
                    d.write?.({ kind: 'bus-send', turn: d.lastTurn ?? 0, nonce: '0'.repeat(32), to: 'emma', subject: 's', body: 'b' });
                }
                return sendMail.apply(this, args);
            });
            return;
        }
        default:
            throw new Error(`unknown fault ${name}: one of settings, refusal, latch, secret, bus`);
    }
}

/** The server's bus-result for each of `nonces`: a receipt (no step of the model: it settles the tool call alone). */
function answerMail(driver: Driver, host: WalkHost, nonces: string[]): void {
    for (const nonce of nonces) {
        if (!host.exited) {
            driver.feed(line({ kind: 'bus-result', nonce, receipt: `nx-1-${nonce}`, error: '' }));
        }
    }
}

// ---- The walk ----

const kModels = ['opus', 'sonnet'];
const kEfforts: EffortLevel[] = ['low', 'high'];

/** One event of the walk, chosen from those that can happen now. */
async function event(rng: Rng, host: WalkHost, driver: Driver, last: { turn: number }, ids: { n: number }): Promise<void> {
    const q = host.query;
    const s = q.session;
    const choices: (() => void)[] = [];
    const add = (weight: number, f: () => void): void => {
        for (let i = 0; i < weight; i++) {
            choices.push(f);
        }
    };
    // the server
    if (!host.sentAny && !host.serverSent) {
        add(5, () => {
            host.serverSent = true;
            const features = rng.chance(75) ? ['secrets'] : ['other'];
            if (host.bus.chance(60)) {
                features.push('native-bus');
            }
            driver.feed(line({ kind: 'server', features }));
        });
    }
    if (host.awaiting === 0) {
        add(6, () => {
            const turn = last.turn + 1 + rng.below(2);
            last.turn = turn;
            host.awaiting = turn;
            host.sentAny = true;
            // The server answers a wake with a send naming it, unless a prompt that waited crosses it.
            const wake = host.woke && rng.chance(70);
            host.woke = false;
            driver.feed(line(wake ? { kind: 'send', turn, prompt: 'woke', wake: true }
                : { kind: 'send', turn, prompt: `prompt ${String(turn)}` }));
        });
    }
    add(3, () => {
        const turn = host.awaiting !== 0 && rng.chance(70) ? host.awaiting : 1 + rng.below(last.turn + 1);
        driver.feed(line({ kind: 'stop', turn }));
    });
    add(2, () => {
        const m: { kind: string; model?: string; effort?: string } = { kind: 'settings' };
        if (rng.chance(60)) {
            m.model = rng.pick(kModels);
        }
        if (m.model === undefined || rng.chance(40)) {
            m.effort = rng.pick(kEfforts);
        }
        driver.feed(line(m));
    });
    if (host.asks.length > 0) {
        add(q.asking > 0 ? 5 : 2, () => {
            const latest = host.asks[host.asks.length - 1] ?? 1;
            const ask = q.asking > 0 && rng.chance(75) ? latest : rng.pick(host.asks);
            const stored = rng.chance(60);
            driver.feed(line(stored
                ? { kind: 'secret', ask, outcome: 'stored' }
                : { kind: 'secret', ask, outcome: 'refused', reason: rng.pick(['no-client', 'busy', 'cancelled', 'timeout', 'malformed']) }));
        });
    }
    add(rng.chance(15) ? 1 : 0, () => { driver.end(); });
    // the query's answers
    if (q.checks.length > 0) {
        add(6, () => {
            const c = q.checks.shift();
            const r = rng.below(100);
            if (q.start.resume !== undefined && r < 20) {
                c?.reject(new Error(`Claude Code returned an error result: ${kLost}: ${q.start.resume}`));
            } else if (r < 24) {
                c?.resolve({ ...kSubscription, apiKeySource: 'ANTHROPIC_API_KEY' });
            } else if (r < 27) {
                c?.reject(new Error('the CLI did not start'));
            } else {
                c?.resolve(kSubscription);
            }
        });
    }
    if (q.holdPrompts) {
        add(4, () => { q.takePrompts(); });
    } else {
        add(1, () => { q.holdPrompts = true; });
    }
    if (q.interrupts.length > 0) {
        add(4, () => {
            const i = q.interrupts.shift();
            if (rng.chance(4)) {
                i?.reject(new Error('the interrupt was refused'));
            } else {
                i?.resolve(undefined);
            }
        });
    }
    if (q.applies.length > 0) {
        add(5, () => { q.applies.shift()?.resolve(undefined); });
    }
    // what the query writes
    const running = host.awaiting !== 0 ? 5 : 1;
    add(3 * running, () => {
        ids.n++;
        q.emit(...openText(s, `m${String(ids.n)}`, 'some text '));
    });
    add(2 * running, () => { q.emit(blockStop(s)); });
    add(running, () => {
        ids.n++;
        q.emit(assistant(s, `a${String(ids.n)}`, [{ type: 'text', text: 'whole' }]));
    });
    add(running, () => {
        ids.n++;
        q.emit(toolUse(s, `t${String(ids.n)}`, 'Bash', { command: 'ls' }));
    });
    add(2 * running, () => {
        if (rng.chance(15)) {
            q.callAskSecret(rng.chance(50) ? '' : 'work', 'oauth-token', 'bad\nwhy');
        } else {
            q.callAskSecret('work', 'oauth-token', 'the login expired');
        }
    });
    add(rng.chance(30) ? running : 0, () => {
        ids.n++;
        const code = rng.chance(30) ? 'authentication_failed' : 'rate_limit';
        q.emit(assistant(s, `e${String(ids.n)}`, [{ type: 'text', text: 'failed' }], code));
    });
    if (q.asking === 0) {
        add(3 * running, () => {
            const r = rng.below(100);
            if (r < 60) {
                q.emit(init(s), result(s));
            } else if (r < 75 || q.start.resume === undefined) {
                q.emit(result(s, { subtype: 'error_during_execution', errors: ['it failed'] }));
            } else {
                q.emit(result(s, { subtype: 'error_during_execution', errors: [`${kLost}: ${q.start.resume}`] }));
            }
        });
    }
    // A refusal: an API key. (Until 2026-12-03 half of these were paid extra usage, a refusal then; the draw stays, so
    // every other event keeps the walk its seed had, the faulty walks' seeds among them.)
    add(rng.chance(20) ? 1 : 0, () => {
        rng.chance(50);
        q.emit(init(s, 'apiKeyHelper'));
    });
    add(rng.chance(15) ? 1 : 0, () => {
        if (q.start.resume !== undefined && rng.chance(60)) {
            q.finish(new Error(`Claude Code returned an error result: ${kLost}: ${q.start.resume}`));
        } else {
            q.finish(new Error('the CLI crashed'));
        }
    });
    rng.pick(choices)();
    await settle();
    // nexus_bus_send at any time: in a Nexus turn, or in one Claude began itself (a background agent's result), and the
    // server's answers to sends, in any order. Chosen from a stream of their own, so every other event keeps the walk
    // its seed had before (the faulty walks' seeds among them).
    const b = host.bus;
    if (!host.exited && b.chance(10)) {
        host.query.callBusSend();
        await settle();
    }
    if (host.mail.length > 0 && b.chance(30)) {
        answerMail(driver, host, host.mail.splice(b.below(host.mail.length), 1));
        await settle();
    }
    // Paid extra usage at any time, from a stream of its own as well: no refusal, the turn goes on, and the driver
    // writes nothing of it to the server (its own log says it once), so it is no step of the model's.
    if (!host.exited && host.extra.chance(5)) {
        const now = host.query;
        now.emit(rateLimit(now.session, { isUsingOverage: true }));
        await settle();
    }
}

async function main(argv: readonly string[]): Promise<number> {
    const args = argv.filter((a) => !a.startsWith('--faulty-'));
    const faults = argv.filter((a) => a.startsWith('--faulty-')).map((a) => a.slice('--faulty-'.length));
    const [seedArg, stepsArg, out] = args;
    const seed = Number(seedArg);
    const steps = Number(stepsArg);
    if (args.length !== 3 || out === undefined || !Number.isSafeInteger(seed) || !Number.isSafeInteger(steps) || steps < 1) {
        process.stderr.write('usage: walk <seed> <steps> [--faulty-settings | --faulty-refusal | --faulty-latch | --faulty-secret | --faulty-bus] <out.tla>\n');
        return 2;
    }
    for (const f of faults) {
        fault(f);
    }
    const rng = new Rng(seed);
    const bus = new Rng(seed + 1000003);
    const extra = new Rng(seed + 2000003);
    const traces: Trace[] = [];
    const ids = { n: 0 };
    let step = 0;
    let lives = 0;
    while (step < steps) {
        lives++;
        const host = new WalkHost();
        host.hold = rng.chance(30);
        host.bus = bus;
        host.extra = extra;
        const resume = rng.chance(40) ? `resumed-${String(lives)}` : undefined;
        const driver = new Driver(host, {
            account: 'walk', cwd: '/walk', settingSources: [], ...(resume === undefined ? {} : { resume }),
            ...(rng.chance(30) ? { model: 'opus' } : {}),
        });
        driver.start();
        await settle();
        const last = { turn: rng.below(3) };
        while (step < steps && !host.exited) {
            step++;
            await event(rng, host, driver, last, ids);
        }
        // Sends still waiting are answered, so no tool call's timer outlives the walk.
        answerMail(driver, host, host.mail.splice(0));
        await settle();
        traces.push(host.trace);
    }
    const records = traces.reduce((n, t) => n + t.records.length, 0);
    const count = (op: string): number => traces.reduce((n, t) => n + t.records.filter((r) => r['op'] === op).length, 0);
    writeTraceModule(out, traces, `walk seed ${String(seed)}, ${String(steps)} events${faults.map((f) => `, faulty ${f}`).join('')}`);
    process.stdout.write(`walk seed ${String(seed)}: ${String(lives)} lives, ${String(records)} steps; `
        + ['server', 'send', 'stop', 'settings', 'ask', 'ask-refused', 'bus-send', 'bus-refused', 'secret', 'apply', 'push', 'take', 'answered', 'result', 'refused', 'failed', 'lost', 'end']
            .map((op) => `${op} ${String(count(op))}`).join(', ') + '\n');
    return 0;
}

main(process.argv.slice(2)).then((code) => { process.exitCode = code; }, (e: unknown) => {
    process.stderr.write(`walk failed: ${e instanceof Error ? e.stack ?? e.message : String(e)}\n`);
    process.exitCode = 1;
});
