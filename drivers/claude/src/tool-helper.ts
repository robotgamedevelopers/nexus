import {execFile} from 'node:child_process';
import {basename} from 'node:path';

import {kDefaultLimits} from './result-cap.js';
import {later, servedWait} from './served.js';

/** The most of a helper's standard output (or error) the driver takes: what a spill file keeps of one answer. */
export const kHelperOutputMax = kDefaultLimits.file;

// args: what follows the store on the helper's command line (nexus-cairn: the session and the previous store).
export interface SessionToolContext {helper: string; store: string; args?: string[]}

/** How long the driver waits for a call of `tool` with `action` (s): tools.json's timeoutSeconds, the helper's own
 * limit and a margin (nexus-sprint ends any nova-sprint verb itself at 10 minutes, tools/sprint kDeadline), or, for a
 * tool that takes one (nexus_secrets exec, nexus_registry), the call's own timeoutSeconds, of any length, and the tool's
 * margin when that is longer (servedWait). */
export function helperWait(tool: string, action: string, args?: unknown): number {
    return servedWait(tool, {...(typeof args === 'object' && args !== null ? args : {}), action});
}

/** What a helper call that ran out of its wait says: a timeout, with its limit, never a failure. */
export function helperTimedOut(helper: string, seconds: number): string {
    return `Timed out after ${seconds} s (the limit), killed: ${basename(helper)} did not answer in time.`;
}

/** The server log's line for one tool call: the helper, its action and its exit, never an argument's value. */
export function logLine(helper: string, args: unknown, code: number | string): string {
    const action = ((args ?? {}) as {action?: unknown}).action;
    const shown = typeof action === 'string' && /^[a-z][a-z -]{0,39}$/u.test(action) ? action : '-';
    return `nexus-mcp: ${basename(helper)} ${shown} exit ${code}`;
}

/** nova-secrets exec's own line (seat, key count, command; never a value). A helper that runs a command through it
 * puts the line on its standard error: it goes to the server's log, never to the AI. Returns stderr without it. */
export const kStarted = 'SECRETS EXEC STARTING ';
export function startedLines(helper: string, stderr: string, log: (line: string) => void): string {
    const kept: string[] = [];
    for (const line of stderr.split(/(?<=\n)/u)) {
        if (line.startsWith(kStarted)) log(`nexus-mcp: ${basename(helper)} ${line.trimEnd()}`);
        else kept.push(line);
    }
    return kept.join('');
}

function helperEnv(): Record<string, string> {
    const out: Record<string, string> = {};
    for (const k of ['NEXUS_WALL_READ', 'NEXUS_WALL_WRITE', 'NEXUS_WALL_DENY'] as const) {
        const v = process.env[k];
        if (v !== undefined) out[k] = v;
    }
    if (out['NEXUS_WALL_WRITE'] !== undefined && process.env['TMPDIR'] !== undefined) {
        out['TMPDIR'] = process.env['TMPDIR'];
    }
    return out;
}

/** callHelper with `set` making the wait's timer: the seam a unit test fills to fire it at once, with no real time. */
export const callHelperWith = (set: (f: () => void, ms: number) => unknown) => async (tool: string, helper: string, args: unknown, ...context: string[]) => {
    const body = JSON.stringify(args);
    if (Buffer.byteLength(body) > 1024 * 1024)
        return {isError: true, content: [{type: 'text' as const, text: 'Tool request exceeds 1 MiB'}]};
    const action = ((args ?? {}) as {action?: string}).action ?? '';
    const seconds = helperWait(tool, action, args);
    return await new Promise<{isError: boolean; content: {type: 'text'; text: string}[]}>(resolve => {
        // A helper's output up to what a spill file keeps reaches capResult whole (result-cap.ts); past it, its start
        // and a line that says so, never an error that loses it.
        // The wait is `later`'s, not execFile's: execFile's timeout is one JavaScript timer, which fires at once past
        // about 24.8 days, and a call's own timeoutSeconds may be any length.
        let timedOut = false;
        let cancel = (): void => undefined;
        const child = execFile(helper, ['mcp-call', ...context], {env: helperEnv(), maxBuffer: kHelperOutputMax},
            (error, stdout, stderr) => {
                cancel();
                if (timedOut) {
                    process.stderr.write(logLine(helper, args, 'timeout') + '\n');
                    resolve({isError: true, content: [{type: 'text', text: helperTimedOut(helper, seconds)}]});
                    return;
                }
                if (error && (error as {code?: unknown}).code === 'ERR_CHILD_PROCESS_STDIO_MAXBUFFER') {
                    process.stderr.write(logLine(helper, args, 'past-max-output') + '\n');
                    resolve({isError: false, content: [{type: 'text', text: `${stdout}\n\n[The tool's output passed `
                        + `${kHelperOutputMax} bytes, all a driver keeps of one answer: what is above is its start.]`}]});
                    return;
                }
                // The driver's standard error is the server's log (src/server/drivers.cpp spawns it inheriting 2).
                const code = error ? (typeof error.code === 'number' ? error.code : error.signal ?? 'error') : 0;
                process.stderr.write(logLine(helper, args, code) + '\n');
                // nexus-sprint puts nova-secrets exec's line on stderr; nexus_secrets exec reports it to the AI on purpose.
                const rest = basename(helper) === 'nexus-sprint' ? startedLines(helper, stderr, line => process.stderr.write(line + '\n')) : stderr;
                resolve({isError: Boolean(error), content: [
                    {type: 'text', text: error ? rest.trim() || 'Tool helper failed' : stdout}]});
            });
        cancel = later(() => { timedOut = true; child.kill('SIGTERM'); }, seconds * 1000, set);
        child.stdin?.on('error', () => { /* execFile reports the exit status */ });
        child.stdin?.end(body);
    });
};

export const callHelper = callHelperWith(setTimeout);
