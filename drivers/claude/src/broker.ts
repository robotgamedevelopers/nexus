// nexus_github and nexus_ssh for a walled Claude AI: GitHub and ssh on the person's own logins, run outside the AI's
// sandbox. The one implementation is the RPC drivers' (drivers/rpc/nexus_rpc/broker_tools.py: its allowlists, its
// copies through the AI's home, its log line); this runs it, one call per process, from the build's RPC runtime beside
// this driver, and lists the tools from the one definition of every nexus tool (drivers/rpc/nexus_rpc/tools.json,
// copied into dist/src by the build).

import {spawn} from 'node:child_process';
import {readFileSync} from 'node:fs';
import {resolve} from 'node:path';
import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {kDriverDir} from './wall.js';

/** The call's binding, from the server and never the AI: who it is logged as, its home, and the fleet's registry
 * (the vault binding: helper, store, project), through which nexus_ssh reads the fleet's machines. */
export interface BrokerContext {ai: string; home: string; registry?: string[]}

/** The build's RPC runtime (docs/builds.md: drivers/rpc beside drivers/claude). */
export const kBrokerPython = resolve(kDriverDir, '../rpc/bin/python');
/** The broker's own bound on a call: 600 s for a command (broker_tools.run), and up to an hour (JOB_MAX_SECONDS) for
 * a nexus_ssh run or wait on its timeoutSeconds. This one only ends a call that outlives both. */
export const kBrokerTimeoutMs = (3600 + 60) * 1000;
const kResultLimit = 4 * 1024 * 1024;

export interface BrokerSpec {name: string; description: string; inputSchema: ObjectSchema}
interface JsonSchema {type?: string; enum?: unknown[]; items?: JsonSchema; minItems?: number; minimum?: number; maximum?: number; description?: string}
interface ObjectSchema {type: 'object'; properties: Record<string, JsonSchema>; required: string[]; additionalProperties?: boolean}

/** The tools as tools.json defines them. */
export function brokerSpecs(file = new URL('tools.json', import.meta.url)): BrokerSpec[] {
    const served = JSON.parse(readFileSync(file, 'utf8')) as Record<string, Omit<BrokerSpec, 'name'>>;
    return ['nexus_github', 'nexus_ssh'].map(name => {
        const spec = served[name];
        if (!spec) throw new Error(`tools.json: no ${name}`);
        return {name, description: spec.description, inputSchema: spec.inputSchema};
    });
}

function zodOf(s: JsonSchema, where: string): z.ZodType {
    let out: z.ZodType;
    if (s.type === 'string' && s.enum) {
        if (!s.enum.every(v => typeof v === 'string') || s.enum.length === 0) throw new Error(`${where}: an enum of strings only`);
        out = z.enum(s.enum as [string, ...string[]]);
    } else if (s.type === 'string') {
        out = z.string();
    } else if (s.type === 'integer' && !s.enum) {
        let n = z.number().int();
        if (typeof s.minimum === 'number') n = n.min(s.minimum);
        if (typeof s.maximum === 'number') n = n.max(s.maximum);
        out = n;
    } else if (s.type === 'array' && s.items?.type === 'string' && !s.items.enum) {
        out = s.minItems ? z.array(z.string()).min(s.minItems) : z.array(z.string());
    } else {
        throw new Error(`${where}: a schema broker.ts does not read (strings, enums of strings, whole numbers and arrays of strings only)`);
    }
    return s.description ? out.describe(s.description) : out;
}

/** An input schema of tools.json as the SDK's raw Zod shape; throws on anything it does not read exactly. */
export function zodShape(spec: BrokerSpec): Record<string, z.ZodType> {
    const s = spec.inputSchema as Partial<ObjectSchema>;
    if (s.type !== 'object' || typeof s.properties !== 'object' || !Array.isArray(s.required)) {
        throw new Error(`${spec.name}: an object schema with properties and required`);
    }
    const required = new Set(s.required);
    return Object.fromEntries(Object.entries(s.properties).map(([key, value]) => {
        const field = zodOf(value, `${spec.name}.${key}`);
        return [key, required.has(key) ? field : field.optional()];
    }));
}

interface Result {[key: string]: unknown; isError: boolean; content: {type: 'text'; text: string}[]}
/** Runs one call: the request on its stdin, the result read from its stdout. A seam for the unit tests. */
export type BrokerRun = (body: string) => Promise<{code: number | string; stdout: string; stderr: string}>;

export const runBroker: BrokerRun = body => new Promise(done => {
    const child = spawn(kBrokerPython, ['-I', '-m', 'nexus_rpc.broker_tools', 'mcp-call'],
        {env: process.env, detached: true, stdio: ['pipe', 'pipe', 'pipe']});
    let stdout = '', stderr = '';
    child.stdout.on('data', (c: Buffer) => { if (stdout.length < kResultLimit) stdout += c.toString('utf8'); });
    child.stderr.on('data', (c: Buffer) => { if (stderr.length < 65536) stderr += c.toString('utf8'); });
    const timer = setTimeout(() => { try { process.kill(-(child.pid ?? 0), 'SIGKILL'); } catch { /* gone */ } }, kBrokerTimeoutMs);
    child.on('error', e => { clearTimeout(timer); done({code: 'error', stdout: '', stderr: e.message}); });
    child.on('close', (code, signal) => { clearTimeout(timer); done({code: code ?? signal ?? 'error', stdout, stderr}); });
    child.stdin.on('error', () => { /* the exit reports it */ });
    child.stdin.end(body);
});

/** One call of `name`: the broker's result, its log line to `log` (the server's log), or an error that says why. */
export async function callBroker(context: BrokerContext | undefined, name: string, args: unknown,
    run: BrokerRun = runBroker, log: (text: string) => void = t => process.stderr.write(t)): Promise<Result> {
    const refused = (text: string): Result => ({isError: true, content: [{type: 'text', text}]});
    if (!context) return refused(`${name} needs a walled AI session`);
    const r = await run(JSON.stringify({name, arguments: args, ai: context.ai, home: context.home,
        registry: context.registry ?? null}));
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
export function brokerTools(getContext: () => BrokerContext | undefined, run: BrokerRun = runBroker, specs = brokerSpecs()) {
    return specs.map(spec => tool(spec.name, spec.description, zodShape(spec),
        async args => callBroker(getContext(), spec.name, args, run)));
}
