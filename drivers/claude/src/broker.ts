// nexus_github and nexus_ssh for a walled Claude AI: GitHub and ssh on the person's own logins, run outside the AI's
// sandbox. The one implementation is the RPC drivers' (drivers/rpc/nexus_rpc/broker_tools.py: its allowlists, its
// copies through the AI's home, its log line); this runs it, one call per process, from the build's RPC runtime beside
// this driver, and lists the tools from the one definition of every nexus tool (drivers/rpc/nexus_rpc/tools.json,
// copied into dist/src by the build).

import {spawn} from 'node:child_process';
import {readFileSync} from 'node:fs';
import {basename, dirname, resolve} from 'node:path';
import {tool} from '@anthropic-ai/claude-agent-sdk';
import type {LedgerAsk} from './bus-sender.js';
import {later, served, servedWait} from './served.js';
import {kDriverDir} from './wall.js';

/** The call's binding, from the server and never the AI: who it is logged as, its home, and the fleet's registry
 * (the vault binding: helper, store, project), through which nexus_ssh reads the fleet's machines, plus tmp dirs. */
export interface BrokerContext {ai: string; home: string; registry?: string[]; tmp?: string[]}

/** The build's RPC runtime (docs/builds.md: drivers/rpc beside drivers/claude). */
export const kBrokerPython = resolve(kDriverDir, '../rpc/bin/python');
/** The broker's own bound on a call (ms): the call's own timeoutSeconds, of any length (no ceiling, roadmap
 * t-fh-own-timeout), or its default, with tools.json's margin (servedWait) and a minute more, so broker_tools' own
 * deadline, and its "Timed out" words, always answer first. This one only ends a call that outlives both. */
export function brokerTimeoutMs(name: string, args: unknown): number {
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

export const runBroker: BrokerRun = (body, timeoutMs) => runModule('nexus_rpc.broker_tools', body, timeoutMs);

/** nexus_agent's one call per process (drivers/rpc/nexus_rpc/agent_tool.py mcp-call). */
export const runAgent: BrokerRun = (body, timeoutMs) => runModule('nexus_rpc.agent_tool', body, timeoutMs);

function runModule(module: string, body: string, timeoutMs: number): ReturnType<BrokerRun> {
    return new Promise(done => {
    const child = spawn(kBrokerPython, ['-I', '-m', module, 'mcp-call'],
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
}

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
        registry: context.registry ?? null, ...(context.tmp === undefined ? {} : {tmp: context.tmp})}),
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

/** nexus_agent's binding, from the server and never the AI: the broker's, and whether the AI is the admin (its
 * --no-sandbox), which decides the accounts it may use and whether a child on the server runs walled. Every Claude AI
 * has it, the admin too (agent_tool.py). */
export interface AgentContext extends BrokerContext {admin: boolean}

/** The server's agents directory for a context, from the server's own vault binding (<root>/vault/<ai>/<slot>), or
 * undefined: never a guess, so a test's binding sweeps nothing. */
export function agentsRoot(context: AgentContext | undefined): string | undefined {
    const slot = context?.registry?.[1];
    if (!slot || basename(dirname(dirname(slot))) !== 'vault') return undefined;
    return resolve(dirname(dirname(dirname(slot))), 'agents');
}

/** How often every driver sweeps nexus_agent's runs (agent_run.SWEEP_SECONDS). */
export const kAgentSweepMs = 600_000;
const sweeping = new Set<string>();

/** nexus_agent's sweeper (agent_run.py sweep): every run no supervisor holds, of every AI, cleaned and ended, now and
 * every ten minutes, whatever any AI does (models/AgentRun.tla Recover). One per server directory per driver. */
export function startAgentSweeper(getContext: () => AgentContext | undefined,
    spawnSweep: (root: string) => void = root => {
        const child = spawn(kBrokerPython, ['-I', '-m', 'nexus_rpc.agent_run', 'sweep', root],
            {env: process.env, detached: true, stdio: 'ignore'});
        child.on('error', () => { /* the next sweep tries again */ });
        child.unref();
    }, every: (run: () => void, ms: number) => void = (run, ms) => { setInterval(run, ms).unref(); }): void {
    const root = agentsRoot(getContext());
    if (!root || sweeping.has(root)) return;
    sweeping.add(root);
    spawnSweep(root);
    every(() => { spawnSweep(root); }, kAgentSweepMs);
}

/** nexus_agent as a tool of the in-process nexus MCP server: one call per process of the RPC runtime's agent_tool. */
export function agentTool(getContext: () => AgentContext | undefined, run: BrokerRun = runAgent) {
    return tool(...served('nexus_agent'), async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'nexus_agent needs a named AI session'}]};
        // At its first call: the binding (the vault) comes with the server's line, after the MCP server was made.
        startAgentSweeper(() => context);
        const r = await run(JSON.stringify({name: 'nexus_agent', arguments: args, ai: context.ai, home: context.home,
            registry: context.registry ?? null, admin: context.admin, ...(context.tmp === undefined ? {} : {tmp: context.tmp})}),
            brokerTimeoutMs('nexus_agent', args));
        for (const line of r.stderr.split('\n')) if (line.startsWith('nexus broker: ')) process.stderr.write(line + '\n');
        if (r.code === 0 && !r.stdoutTruncated) {
            try {
                const result = JSON.parse(r.stdout) as {isError?: unknown; content?: unknown};
                if (Array.isArray(result.content)) return {isError: result.isError === true, content: result.content as Result['content']};
            } catch { /* below */ }
        }
        return {isError: true, content: [{type: 'text' as const, text: r.code === 'error' && r.stderr.includes('ENOENT')
            ? `nexus_agent could not run: the RPC driver runtime is not at ${kBrokerPython}.`
            : `nexus_agent failed (exit ${String(r.code)}): ${r.stderr.trim().split('\n').filter(l => !l.startsWith('nexus broker: ')).join(' ').slice(0, 500) || 'no output'}`}]};
    });
}
