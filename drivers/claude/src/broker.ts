// nexus_github and nexus_ssh for a walled Claude AI: GitHub and ssh on the person's own logins, run outside the AI's
// sandbox. The one implementation is the RPC drivers' (drivers/rpc/nexus_rpc/broker_tools.py: its allowlists, its
// copies through the AI's home, its log line); this runs it, one call per process, from the build's RPC runtime beside
// this driver, and lists the tools from the one definition of every nexus tool (drivers/rpc/nexus_rpc/tools.json,
// copied into dist/src by the build).

import {spawn} from 'node:child_process';
import {readFileSync} from 'node:fs';
import {resolve} from 'node:path';
import {tool} from '@anthropic-ai/claude-agent-sdk';
import type {SshFields} from './protocol.js';
import {served} from './served.js';
import {kDriverDir} from './wall.js';

/** The call's binding, from the server and never the AI: who it is logged as, its home, and the fleet's registry
 * (the vault binding: helper, store, project), through which nexus_ssh reads the fleet's machines. `server`: nexus_ssh
 * runs in nexus-server as the AI itself, for every AI but the admin (docs/ai-users.md "ssh"): one `ssh` line per
 * request broker_tools makes, answered by its bus-result. */
export interface BrokerContext {ai: string; home: string; registry?: string[]; server?: SshServer}
export type SshServer = (request: SshFields, waitMs: number) => Promise<{receipt: string; error: string}>;

/** The build's RPC runtime (docs/builds.md: drivers/rpc beside drivers/claude). */
export const kBrokerPython = resolve(kDriverDir, '../rpc/bin/python');
/** The broker's own bound on a call: 600 s for a command (broker_tools.run), and up to an hour (JOB_MAX_SECONDS) for
 * a nexus_ssh run or wait on its timeoutSeconds. This one only ends a call that outlives both. */
export const kBrokerTimeoutMs = (3600 + 60) * 1000;
const kResultLimit = 4 * 1024 * 1024;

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
/** Runs one call: the request on its stdin, the result read from its stdout. With `serve` (a call the server takes,
 * BrokerContext.server), the request is one line and stdin stays open: each line broker_tools writes that holds `ssh`
 * is a request for the server, answered on stdin with one line, and the last line is the result. A seam for the unit
 * tests. */
export type BrokerRun = (body: string, serve?: (line: string) => Promise<string>) =>
    Promise<{code: number | string; stdout: string; stderr: string}>;

export const runBroker: BrokerRun = (body, serve) => new Promise(done => {
    const child = spawn(kBrokerPython, ['-I', '-m', 'nexus_rpc.broker_tools', 'mcp-call'],
        {env: process.env, detached: true, stdio: ['pipe', 'pipe', 'pipe']});
    let stdout = '', stderr = '', pending = '';
    child.stdout.on('data', (c: Buffer) => {
        if (!serve) { if (stdout.length < kResultLimit) stdout += c.toString('utf8'); return; }
        pending += c.toString('utf8');
        for (let nl = pending.indexOf('\n'); nl >= 0; nl = pending.indexOf('\n')) {
            const line = pending.slice(0, nl);
            pending = pending.slice(nl + 1);
            if (line.startsWith('{"ssh":')) void serve(line).then(answer => { child.stdin.write(answer + '\n'); });
            else if (stdout.length < kResultLimit) stdout = line;
        }
    });
    child.stderr.on('data', (c: Buffer) => { if (stderr.length < 65536) stderr += c.toString('utf8'); });
    const timer = setTimeout(() => { try { process.kill(-(child.pid ?? 0), 'SIGKILL'); } catch { /* gone */ } }, kBrokerTimeoutMs);
    child.on('error', e => { clearTimeout(timer); done({code: 'error', stdout: '', stderr: e.message}); });
    child.on('close', (code, signal) => {
        clearTimeout(timer);
        if (serve && pending !== '' && !pending.startsWith('{"ssh":')) stdout = pending;
        done({code: code ?? signal ?? 'error', stdout, stderr});
    });
    child.stdin.on('error', () => { /* the exit reports it */ });
    if (serve) child.stdin.write(body + '\n');
    else child.stdin.end(body);
});

/** One call of `name`: the broker's result, its log line to `log` (the server's log), or an error that says why. */
export async function callBroker(context: BrokerContext | undefined, name: string, args: unknown,
    run: BrokerRun = runBroker, log: (text: string) => void = t => process.stderr.write(t)): Promise<Result> {
    const refused = (text: string): Result => ({isError: true, content: [{type: 'text', text}]});
    if (!context) return refused(`${name} needs a walled AI session`);
    const server = name === 'nexus_ssh' ? context.server : undefined;
    // A request broker_tools makes of the server ({"ssh": fields, "wait": seconds}), answered with its bus-result.
    const serve = server && (async (line: string) => {
        try {
            const asked = JSON.parse(line) as {ssh: SshFields; wait: number};
            return JSON.stringify(await server(asked.ssh, asked.wait * 1000));
        } catch (e) {
            return JSON.stringify({receipt: '', error: `The ssh request could not be sent: ${(e as Error).message}`});
        }
    });
    const r = await run(JSON.stringify({name, arguments: args, ai: context.ai, home: context.home,
        registry: context.registry ?? null, ...(serve ? {server: true} : {})}), serve || undefined);
    // broker_tools writes the call's one line for the server log ("nexus broker: ..."); never an argument's value.
    for (const line of r.stderr.split('\n')) if (line.startsWith('nexus broker: ')) log(line + '\n');
    if (r.code === 0) {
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
