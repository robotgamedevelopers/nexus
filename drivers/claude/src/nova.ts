// nova-tools commands as nexus MCP tools: nexus_fleet, nexus_sandbox and nexus_go_cache_clean, each run by the
// nexus-nova helper (tools/nova), which calls the nova-* command itself: its messages and exit codes pass through.
// The same tools as drivers/rpc/nexus_rpc/nova_tool.py. A call's output streams back as it comes (an MCP progress
// notification per line, when the call carried a progressToken), and its result is "Exit N" and the output, an error
// when N is not 0, as project_shell's is.

import {spawn} from 'node:child_process';
import {StringDecoder} from 'node:string_decoder';
import {tool} from '@anthropic-ai/claude-agent-sdk';
import {served, servedTimeout} from './served.js';
import {logLine} from './tool-helper.js';

/** A play or a sandboxed build can run for hours: tools.json's bound for these tools (timeoutSeconds). */
export const kNovaTimeoutMs = Math.max(...(['nexus_fleet', 'nexus_sandbox', 'nexus_go_cache_clean'] as const).map(n => servedTimeout(n))) * 1000;
/** What the result keeps: the end of a long play (its recap and its failure) matters most. */
export const kNovaKeep = 131072;
/** Output lines waiting to stream as progress, at most: a flood of short lines holds no more than this in memory. */
export const kNovaLinesQueued = 1024;

/** fleet: nexus_fleet's context for the helper, from the server and never the AI: '--admin' for ais.json's admin, then the
 * server's fleet-config directory and the AI's name, whose tool-grants may hold fleet.run (tools/nova fleetAllowed). */
export interface NovaContext {helper: string; sandbox?: string; fleet?: string[]}
export type NovaName = 'nexus_fleet' | 'nexus_sandbox' | 'nexus_go_cache_clean';
const kTool: Record<NovaName, string> = {nexus_fleet: 'fleet', nexus_sandbox: 'sandbox', nexus_go_cache_clean: 'go-cache-clean'};

export function novaArgv(context: NovaContext, name: NovaName): string[] {
    const t = kTool[name];
    return [context.helper, 'mcp-call', t, ...(t === 'sandbox' && context.sandbox ? [context.sandbox] : []), ...(t === 'fleet' ? context.fleet ?? [] : [])];
}

/** Runs nexus-nova: each output line to `line` as it comes. Resolves to the exit and the output kept. */
export type NovaRun = (argv: string[], body: string, line: (text: string) => Promise<void>) => Promise<{code: number | string; text: string}>;

/** runNova with `start` in place of spawn: a seam for the unit tests. */
export const runNovaOn = (start: typeof spawn, timeoutMs = kNovaTimeoutMs): NovaRun => (argv, body, line) => new Promise(resolve => {
    const [program, ...args] = argv;
    const child = start(program ?? '', args, {env: process.env, detached: true, stdio: ['pipe', 'pipe', 'pipe']});
    let kept = '', cut = false, settled = false, pending = Promise.resolve(), waiting = 0, skipped = 0;
    // Each line streams once the one before it has. At most kNovaLinesQueued wait: a line past that is not streamed,
    // and the next streamed says how many were not. The result keeps the output's end whatever streams.
    const queue = (text: string) => {
        waiting += 1;
        pending = pending.then(() => line(text)).catch(() => undefined).finally(() => { waiting -= 1; });
    };
    const notice = () => {
        if (skipped) queue(`[${skipped} lines not streamed: the result holds the output's end]`);
        skipped = 0;
    };
    const stream = (l: string) => {
        if (waiting + (skipped ? 2 : 1) > kNovaLinesQueued) {
            skipped += 1;
            return;
        }
        notice();
        queue(l);
    };
    const makeStream = () => {
        const decoder = new StringDecoder('utf8');
        let partial = '';
        const pushText = (text: string) => {
            if (text === '') return;
            const lines = (partial + text).split('\n');
            partial = lines.pop() ?? '';
            // A line with no end yet streams in pieces of kNovaKeep, never held whole.
            while (partial.length > kNovaKeep) {
                lines.push(partial.slice(0, kNovaKeep));
                partial = partial.slice(kNovaKeep);
            }
            for (const l of lines) stream(l);
            kept += text;
            if (kept.length > kNovaKeep) { kept = kept.slice(kept.length - kNovaKeep); cut = true; }
        };
        return {
            take: (chunk: Buffer) => { pushText(decoder.write(chunk)); },
            flush: () => {
                pushText(decoder.end());
                if (partial) { stream(partial); partial = ''; }
            },
        };
    };
    const outStream = makeStream(), errStream = makeStream();
    child.stdout.on('data', outStream.take);
    child.stderr.on('data', errStream.take);
    const timer = setTimeout(() => {
        if (child.pid !== undefined && child.pid > 0) {
            try { process.kill(-child.pid, 'SIGKILL'); } catch { /* gone */ }
        }
    }, timeoutMs);
    child.on('error', error => {
        if (settled) return;
        settled = true;
        clearTimeout(timer);
        resolve({code: 'error', text: `nexus-nova: ${error.message}\n`});
    });
    child.on('close', (code, signal) => {
        if (settled) return;
        settled = true;
        clearTimeout(timer);
        outStream.flush();
        errStream.flush();
        notice();
        void pending.then(() => { resolve({code: code ?? signal ?? 'error', text: (cut ? '[earlier output cut]\n' : '') + kept}); });
    });
    child.stdin.on('error', () => { /* the exit reports it */ });
    child.stdin.end(body);
});

export const runNova: NovaRun = runNovaOn(spawn);

/** What the SDK's MCP server gives a tool call beside its arguments: the caller's progress token and a way to notify. */
interface CallExtra {
    _meta?: {progressToken?: string | number};
    sendNotification?: (n: {method: 'notifications/progress'; params: {progressToken: string | number; progress: number; message: string}}) => Promise<void>;
}

/** One call: logged to the server log (the driver's standard error) by helper, tool, action and exit, never a value. */
export async function callNova(context: NovaContext, name: NovaName, args: unknown, extra?: CallExtra, run: NovaRun = runNova,
    log: (text: string) => void = text => { process.stderr.write(text); }) {
    const body = JSON.stringify(args);
    if (Buffer.byteLength(body) > 1024 * 1024)
        return {isError: true, content: [{type: 'text' as const, text: 'Tool request exceeds 1 MiB'}]};
    const token = extra?._meta?.progressToken;
    let count = 0;
    const line = async (message: string) => {
        if (token === undefined || !extra?.sendNotification) return;
        count += 1;
        await extra.sendNotification({method: 'notifications/progress', params: {progressToken: token, progress: count, message}});
    };
    const {code, text} = await run(novaArgv(context, name), body, line);
    log(logLine(`${context.helper} ${kTool[name]}`, args, code) + '\n');
    return {isError: code !== 0, content: [{type: 'text' as const, text: `Exit ${code}\n${text}`}]};
}

export function novaTools(getContext: () => NovaContext | undefined) {
    const call = (name: NovaName) => async (args: unknown, extra: unknown) => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'nova tools unavailable'}]};
        if (name === 'nexus_sandbox' && !context.sandbox)
            return {isError: true, content: [{type: 'text' as const, text: 'This nexus server has no packaged nexus-sandbox'}]};
        return callNova(context, name, args, extra as CallExtra);
    };
    const fleet = tool(...served('nexus_fleet'), call('nexus_fleet'));
    const sandbox = tool(...served('nexus_sandbox'), call('nexus_sandbox'));
    const cache = tool(...served('nexus_go_cache_clean'), call('nexus_go_cache_clean'));
    return [fleet, sandbox, cache];
}
