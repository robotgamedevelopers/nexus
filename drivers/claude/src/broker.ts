// nexus_github and nexus_ssh for a walled Claude AI: GitHub and ssh on the person's own logins, run outside the AI's
// sandbox. The one implementation is the RPC drivers' (drivers/rpc/nexus_rpc/broker_tools.py: its allowlists, its
// copies through the AI's home, its log line); this runs it, one call per process, from the build's RPC runtime beside
// this driver, and lists the tools from the one definition of every nexus tool (drivers/rpc/nexus_rpc/tools.json,
// copied into dist/src by the build).

import {spawn} from 'node:child_process';
import {readFileSync} from 'node:fs';
import {resolve} from 'node:path';
import {tool} from '@anthropic-ai/claude-agent-sdk';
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

/** One call of `name`: the broker's result, its log line to `log` (the server's log), or an error that says why. */
export async function callBroker(context: BrokerContext | undefined, name: string, args: unknown,
    run: BrokerRun = runBroker, log: (text: string) => void = t => process.stderr.write(t)): Promise<Result> {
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
            const result = JSON.parse(r.stdout) as {isError?: unknown; content?: unknown};
            if (Array.isArray(result.content)) return {isError: result.isError === true, content: result.content as Result['content']};
        } catch { /* below */ }
    }
    log(`nexus-mcp: broker ${name} exit ${r.code}\n`);
    return refused(r.code === 'error' && r.stderr.includes('ENOENT')
        ? `${name} could not run: the RPC driver runtime is not at ${kBrokerPython}. Stage drivers/rpc beside drivers/claude in the build (docs/builds.md).`
        : `${name} failed (exit ${r.code}): ${r.stderr.trim().split('\n').filter(l => !l.startsWith('nexus broker: ')).join(' ').slice(0, 500) || 'no output'}`);
}

/** nexus_github and nexus_ssh as tools of the in-process nexus MCP server. */
export function brokerTools(getContext: () => BrokerContext | undefined, run: BrokerRun = runBroker) {
    return [tool(...served('nexus_github'), async args => callBroker(getContext(), 'nexus_github', args, run)),
        tool(...served('nexus_ssh'), async args => callBroker(getContext(), 'nexus_ssh', args, run))];
}
