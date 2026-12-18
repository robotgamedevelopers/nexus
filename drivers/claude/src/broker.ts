// nexus_github and nexus_ssh for a walled Claude AI: GitHub and ssh on the person's own logins, run outside the AI's
// sandbox. The one implementation is the RPC drivers' (drivers/rpc/nexus_rpc/broker_tools.py: its allowlists, its
// copies through the AI's home, its log line); this runs it, one call per process, from the build's RPC runtime beside
// this driver, and lists the tools from the one definition of every nexus tool (drivers/rpc/nexus_rpc/tools.json,
// copied into dist/src by the build).

import {spawn} from 'node:child_process';
import {readFileSync} from 'node:fs';
import {resolve} from 'node:path';
import {tool} from '@anthropic-ai/claude-agent-sdk';
import type {LedgerAsk} from './bus-sender.js';
import {later, served, servedWait} from './served.js';
import {kDriverDir} from './wall.js';

/** The call's binding, from the server and never the AI: who it is logged as, its home, and the fleet's registry
 * (the vault binding: helper, store, project), through which nexus_ssh reads the fleet's machines, plus tmp dirs, and
 * the deploy logins the launcher routed for this AI (--ssh-login, as given: broker_tools.own_logins keeps the ones
 * that name `ai` and reads each whole). */
export interface BrokerContext {ai: string; home: string; registry?: string[]; tmp?: string[]; logins?: string[]}

/** The fields of a --ssh-login route, as the launcher writes it (policy/nexus_policy.py ssh_login_flags). */
const kLoginFields = ['ai', 'host', 'host_key', 'key', 'known_hosts', 'name', 'port', 'user'];
const kLoginName = /^(?!.*\.\.)[a-z0-9][a-z0-9.-]{0,252}$/;
/** An absolute path with no '.' or '..' part and no control character (broker_tools.parse_logins checks it is
 * exactly login_files' for its AI). */
const kLoginPath = /^(?:\/(?!\.\.?(?:\/|$))[^/]+)+$/;
const isLoginPath = (text: unknown): boolean => typeof text === 'string' && kLoginPath.test(text)
    && !Array.from(text).some(c => c.charCodeAt(0) < 32 || c.charCodeAt(0) === 127);

/** The launcher's --ssh-login values, read whole, as broker_tools.parse_logins reads them again at each call: exactly
 * kLoginFields, names that read, a port, and a key and known_hosts that are absolute paths, the key named for its AI;
 * throws on anything else. */
export function sshLogins(values: readonly string[]): Record<string, unknown>[] {
    return values.map(text => {
        const route = JSON.parse(text) as unknown;
        if (typeof route !== 'object' || route === null || Array.isArray(route)) throw new Error('not an object');
        const r = route as Record<string, unknown>;
        if (Object.keys(r).sort().join(',') !== kLoginFields.join(',')) throw new Error('not the route\'s fields');
        const {ai, host, host_key: hostKey, key, known_hosts: knownHosts, name, port, user} = r;
        if (typeof ai !== 'string' || !/^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$/.test(ai) || ai.includes('..')) throw new Error('ai');
        for (const each of [host, hostKey]) if (typeof each !== 'string' || !kLoginName.test(each)) throw new Error('name');
        if (typeof name !== 'string' || !/^[a-z0-9][a-z0-9-]{0,62}$/.test(name)) throw new Error('name');
        if (typeof user !== 'string' || !/^[a-z_][a-z0-9_-]{0,31}$/.test(user)) throw new Error('user');
        if (typeof port !== 'number' || !Number.isInteger(port) || port < 1 || port > 65535) throw new Error('port');
        for (const each of [key, knownHosts]) if (!isLoginPath(each)) throw new Error('path');
        if (!(key as string).endsWith('/' + ai)) throw new Error('key');
        return r;
    });
}

/** The build's RPC runtime (docs/builds.md: drivers/rpc beside drivers/claude). */
export const kBrokerPython = resolve(kDriverDir, '../rpc/bin/python');
/** The broker's own bound on a call (ms): the call's own timeoutSeconds, of any length (no ceiling, roadmap
 * t-fh-own-timeout), or its default, with tools.json's margin (servedWait) and a minute more, so broker_tools' own
 * deadline, and its "Timed out" words, always answer first. This one only ends a call that outlives both; a login
 * with no timeoutSeconds has none (Infinity: `later` sets its timer again for ever). */
export function brokerTimeoutMs(name: string, args: unknown): number {
    // nexus_ssh login has no default deadline (Glenn, 2026-12-16: "I have no time limit for a deploy."): with no
    // timeoutSeconds of the AI's own it runs until the gate answers (broker_tools.LOGIN_SECONDS), and so does its broker.
    const given = (args ?? {}) as {action?: unknown; timeoutSeconds?: unknown};
    if (name === 'nexus_ssh' && given.action === 'login' && (given.timeoutSeconds === undefined || given.timeoutSeconds === null))
        return Number.POSITIVE_INFINITY;
    return (servedWait(name, args) + 60) * 1000;
}
export const kResultLimit = 4 * 1024 * 1024;

/** Accumulates raw Buffer chunks up to a byte limit before decoding UTF-8, avoiding split code-point corruption. */
export function collectChunks(limit: number): {
    push(chunk: Buffer): void;
    done(): {text: string; truncated: boolean};
} {
    const chunks: Buffer[] = [];
    let bytes = 0;
    let truncated = false;
    return {
        push(c: Buffer) {
            if (truncated) return;
            const room = limit - bytes;
            if (room <= 0) {
                truncated = true;
                return;
            }
            if (c.length > room) {
                chunks.push(c.subarray(0, room));
                bytes += room;
                truncated = true;
                return;
            }
            chunks.push(c);
            bytes += c.length;
        },
        done() {
            return {text: Buffer.concat(chunks).toString('utf8'), truncated};
        },
    };
}

export interface BrokerSpec {name: string; description: string; inputSchema: ObjectSchema}
interface ObjectSchema {type: 'object'; properties: Record<string, unknown>; required: string[]; additionalProperties?: boolean}

/** The tools as tools.json defines them. */
export function brokerSpecs(file = new URL('tools.json', import.meta.url)): BrokerSpec[] {
    const defined = JSON.parse(readFileSync(file, 'utf8')) as Record<string, Omit<BrokerSpec, 'name'>>;
    return ['nexus_github', 'nexus_ssh'].map(name => {
        const spec = defined[name];
        if (!spec) throw new Error(`tools.json: no ${name}`);
        return {name, description: spec.description, inputSchema: spec.inputSchema};
    });
}

interface Result {[key: string]: unknown; isError: boolean; content: {type: 'text'; text: string}[]}
/** Runs one call: the request on its stdin, the result read from its stdout. A seam for the unit tests. */
export type BrokerRun = (body: string, timeoutMs: number) => Promise<{
    code: number | string; stdout: string; stderr: string; stdoutTruncated?: boolean;
}>;

export const runBroker: BrokerRun = (body, timeoutMs) => new Promise(done => {
    const child = spawn(kBrokerPython, ['-I', '-m', 'nexus_rpc.broker_tools', 'mcp-call'],
        {env: process.env, detached: true, stdio: ['pipe', 'pipe', 'pipe']});
    const out = collectChunks(kResultLimit);
    const err = collectChunks(65536);
    child.stdout.on('data', (c: Buffer) => { out.push(c); });
    child.stderr.on('data', (c: Buffer) => { err.push(c); });
    const cancel = later(() => { try { process.kill(-(child.pid ?? 0), 'SIGKILL'); } catch { /* gone */ } }, timeoutMs);
    child.on('error', e => { cancel(); done({code: 'error', stdout: '', stderr: e.message}); });
    child.on('close', (code, signal) => {
        cancel();
        const stdout = out.done();
        const stderr = err.done();
        done({code: code ?? signal ?? 'error', stdout: stdout.text, stderr: stderr.text, stdoutTruncated: stdout.truncated});
    });
    child.stdin.on('error', () => { /* the exit reports it */ });
    child.stdin.end(body);
});

const kWaitPrompt = 'Wait for it with nexus_ssh action wait';

function cleanPreview(text: unknown): string {
    if (typeof text !== 'string') return '';
    let cleaned = '';
    for (const ch of text) {
        const code = ch.charCodeAt(0);
        cleaned += (code < 0x20 || (code >= 0x7f && code <= 0x9f) || ch === '\u2028' || ch === '\u2029') ? ' ' : ch;
    }
    return cleaned.replace(/\s+/g, ' ').trim();
}

function capPrintable(text: string, limit = 180): string {
    if (text.length <= limit && Buffer.byteLength(text, 'utf8') <= limit) return text;
    const suffix = limit > 3 ? '...' : '';
    const budget = limit - suffix.length;
    let out = '';
    let bytes = 0;
    for (const ch of text) {
        if (out.length + ch.length > budget) break;
        const chBytes = Buffer.byteLength(ch, 'utf8');
        if (bytes + chBytes > budget) break;
        out += ch;
        bytes += chBytes;
    }
    return out + suffix;
}

function sshJobWhat(host: string, job: string, command: unknown): string {
    const prefix = `nexus_ssh job ${job} on ${host}`;
    const preview = cleanPreview(command);
    return capPrintable(preview ? `${prefix}: ${preview}` : prefix, 180);
}

function escapeRegex(text: string): string {
    return text.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
}

async function recordSshLedger(ledger: LedgerAsk | undefined, sshJobs: Map<string, string> | undefined,
    args: unknown, result: Result, jobCompleted?: boolean): Promise<void> {
    if (!ledger || !args || typeof args !== 'object') return;
    const a = args as Record<string, unknown>;
    const text = result.content.map(c => c.text).join('\n');
    try {
        if (a['action'] === 'run') {
            const match = /Wait for it with nexus_ssh action wait, host ([^\s,]+), job ([0-9a-f]{16})/.exec(text);
            const host = match?.[1];
            const job = match?.[2];
            if (!host || !job) return;
            const ans = await ledger({
                action: 'declare',
                what: sshJobWhat(host, job, a['command']),
                how_to_stop: `nexus_ssh action wait, host ${host}, job ${job}`,
            });
            if (!ans.error) {
                const idMatch = /^Declared (own-[0-9]+):/m.exec(ans.receipt);
                if (idMatch?.[1]) sshJobs?.set(`${host}\0${job}`, idMatch[1]);
            }
        } else if (a['action'] === 'wait') {
            const host = typeof a['host'] === 'string' ? a['host'] : '';
            const job = typeof a['job'] === 'string' ? a['job'] : '';
            if (!host || !/^[0-9a-f]{16}$/.test(job)) return;
            const finished = !text.includes(kWaitPrompt) &&
                (jobCompleted ?? text.startsWith('Exit '));
            if (!finished) return;
            const key = `${host}\0${job}`;
            let ownId = sshJobs?.get(key);
            sshJobs?.delete(key);
            if (!ownId) {
                const listed = await ledger({action: 'list'});
                if (!listed.error) {
                    const pattern = new RegExp(
                        `^- (own-[0-9]+): nexus_ssh job ${escapeRegex(job)} on ${escapeRegex(host)}(?::|\\s|$)`, 'm');
                    ownId = pattern.exec(listed.receipt)?.[1];
                }
            }
            if (ownId) await ledger({action: 'release', id: ownId});
        }
    } catch { /* best-effort: never fail nexus_ssh */ }
}

/** One call of `name`: the broker's result, its log line to `log` (the server's log), or an error that says why. */
export async function callBroker(context: BrokerContext | undefined, name: string, args: unknown,
    run: BrokerRun = runBroker, log: (text: string) => void = t => process.stderr.write(t),
    ledger?: LedgerAsk, sshJobs?: Map<string, string>): Promise<Result> {
    const refused = (text: string): Result => ({isError: true, content: [{type: 'text', text}]});
    if (!context) return refused(`${name} needs a walled AI session`);
    const r = await run(JSON.stringify({name, arguments: args, ai: context.ai, home: context.home,
        registry: context.registry ?? null, ...(context.tmp === undefined ? {} : {tmp: context.tmp}),
        ...(context.logins?.length ? {logins: context.logins} : {})}),
        brokerTimeoutMs(name, args));
    // broker_tools writes the call's one line for the server log ("nexus broker: ..."); never an argument's value.
    for (const line of r.stderr.split('\n')) if (line.startsWith('nexus broker: ')) log(line + '\n');
    if (r.code === 0) {
        if (r.stdoutTruncated) {
            log(`nexus-mcp: broker ${name} output exceeded ${kResultLimit} bytes\n`);
            return refused(`${name} failed: broker output exceeded ${kResultLimit} bytes`);
        }
        try {
            const result = JSON.parse(r.stdout) as {isError?: unknown; content?: unknown; jobCompleted?: unknown};
            if (Array.isArray(result.content)) {
                const out: Result = {isError: result.isError === true, content: result.content as Result['content']};
                if (name === 'nexus_ssh') {
                    const completed = typeof result.jobCompleted === 'boolean' ? result.jobCompleted : undefined;
                    await recordSshLedger(ledger, sshJobs, args, out, completed);
                }
                return out;
            }
        } catch { /* below */ }
    }
    log(`nexus-mcp: broker ${name} exit ${r.code}\n`);
    return refused(r.code === 'error' && r.stderr.includes('ENOENT')
        ? `${name} could not run: the RPC driver runtime is not at ${kBrokerPython}. Stage drivers/rpc beside drivers/claude in the build (docs/builds.md).`
        : `${name} failed (exit ${r.code}): ${r.stderr.trim().split('\n').filter(l => !l.startsWith('nexus broker: ')).join(' ').slice(0, 500) || 'no output'}`);
}

/** nexus_github and nexus_ssh as tools of the in-process nexus MCP server. */
export function brokerTools(getContext: () => BrokerContext | undefined, run: BrokerRun = runBroker, ledger?: LedgerAsk) {
    const sshJobs = new Map<string, string>();
    return [tool(...served('nexus_github'), async args => callBroker(getContext(), 'nexus_github', args, run)),
        tool(...served('nexus_ssh'), async args => callBroker(getContext(), 'nexus_ssh', args, run, undefined, ledger, sshJobs))];
}

// The sweep of the AI's automatic nexus_ssh declarations (docs/coming-back.md "Jobs on other machines": released when
// the job completes, whether or not the AI waits on it; models/StopGrey.tla FinishedReleased), as the rpc driver's
// (drivers/rpc/nexus_rpc/broker_tools.py sweep_ssh_jobs): at each turn's start and after each turn's done, and again
// again while any stays held: kSweepEveryMs after a sweep that released one, twice the last wait after each that
// released none, up to kSweepLongestMs; a kick within kSweepGapMs of the last sweep's start waits out the gap. Bounded:
// at most kSweepMost jobs a sweep, a wait of no seconds on each, one try a machine a sweep. Released: a job the machine
// says exited (a wrapper gone without an exit is one), and one it has no record of (collected over a day ago, or run as
// another login than the AI reaches it as now), which asked again is refused the same way for ever (2026-12-18: 18
// jobs run as nova, asked as stella every sweep for 16 hours, 2,579 refused waits). Running or unreached: held.
export const kSweepEveryMs = 600_000;
export const kSweepLongestMs = 4 * 3_600_000;
export const kSweepGapMs = 60_000;
export const kSweepMost = 32;
const kSweepListed = /^-\s+(own-[0-9]+):\s+nexus_ssh job ([0-9a-f]{16}) on ([A-Za-z0-9][A-Za-z0-9._-]*)(?::|\s|$)/gm;

/** Releases each automatic nexus_ssh declaration whose job `ended` says is done with (true: exited, or unknown to the
 *  machine; false: running; null: not reached). The count still held, or null when the ledger could not be read. */
export async function sweepSshJobs(ledger: LedgerAsk,
    ended: (host: string, job: string) => Promise<boolean | null>): Promise<number | null> {
    const listed = await ledger({action: 'list'});
    if (listed.error) return null;
    let held = 0;
    const unreached = new Set<string>();
    for (const m of [...listed.receipt.matchAll(kSweepListed)].slice(0, kSweepMost)) {
        const [, ownId, job, host] = m as unknown as [string, string, string, string];
        if (unreached.has(host)) { held++; continue; }
        let state: boolean | null;
        try { state = await ended(host, job); } catch { state = null; }
        if (state === null) unreached.add(host);
        if (state !== true) { held++; continue; }
        const answer = await ledger({action: 'release', id: ownId});
        if (answer.error) held++;
    }
    return held;
}

/** Whether nexus_ssh job `job` on `host` is done with: true when it exited or the machine has no record of it; false
 *  while it runs; null when the machine was not reached. A wait of no seconds through the broker, as the AI's own wait goes. */
export async function jobEnded(context: BrokerContext | undefined, host: string, job: string,
    run: BrokerRun = runBroker): Promise<boolean | null> {
    if (!context) return null;
    const r = await run(JSON.stringify({name: 'nexus_ssh', arguments: {action: 'wait', host, job, timeoutSeconds: 0},
        ai: context.ai, home: context.home, registry: context.registry ?? null,
        ...(context.tmp === undefined ? {} : {tmp: context.tmp})}), brokerTimeoutMs('nexus_ssh', {timeoutSeconds: 0}));
    if (r.code !== 0 || r.stdoutTruncated) return null;
    try {
        const state = (JSON.parse(r.stdout) as {jobState?: unknown}).jobState;
        return state === 'exit' || state === 'unknown' ? true : state === 'running' ? false : null;
    } catch { return null; }
}

/** The driver's sweep loop: kick() sweeps, in place of any loop waiting: now, or once kSweepGapMs has passed since the
 *  last sweep began; again while any declaration stays held, kSweepEveryMs after a sweep that released one and twice
 *  the last wait after one that released none, up to kSweepLongestMs; it stops when none is held, or the ledger could
 *  not be read. `clock` is monotonic milliseconds. */
export class JobSweeper {
    running: Promise<void> = Promise.resolve();
    private generation = 0;
    private last: number | undefined;     // when the last sweep began
    constructor(private readonly sweep: () => Promise<number | null>,
        private readonly sleep: (ms: number) => Promise<void> =
            ms => new Promise(r => { setTimeout(r, ms).unref(); }),
        private readonly clock: () => number = () => performance.now(),
        private readonly gapMs = kSweepGapMs) {}

    kick(): void {
        const generation = ++this.generation;
        this.running = this.loop(generation);
    }

    close(): void { ++this.generation; }

    private async loop(generation: number): Promise<void> {
        if (this.last !== undefined) {
            const gap = this.last + this.gapMs - this.clock();
            if (gap > 0) {
                await this.sleep(gap);
                if (generation !== this.generation) return;
            }
        }
        let before: number | undefined, wait = kSweepEveryMs;
        for (;;) {
            this.last = this.clock();
            let held: number | null;
            try { held = await this.sweep(); } catch { return; }
            if (!held || generation !== this.generation) return;
            wait = before === undefined || held < before ? kSweepEveryMs : Math.min(wait * 2, kSweepLongestMs);
            before = held;
            await this.sleep(wait);
            if (generation !== this.generation) return;
        }
    }
}
