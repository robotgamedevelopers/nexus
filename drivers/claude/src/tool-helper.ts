import {execFile} from 'node:child_process';
import {basename} from 'node:path';

// args: what follows the store on the helper's command line (nexus-cairn: the session and the previous store).
export interface SessionToolContext {helper: string; store: string; args?: string[]}

/** The calls that run a command, and how long the driver waits for each (s): the helper's own limit and a margin. */
export const kLongCalls: Readonly<Record<string, Readonly<Record<string, number | undefined>> | undefined>> = {
    'nexus-reserve': {run: 10815, sandbox: 10815},
    'nexus-secrets': {exec: 615, registry: 615},
    // Every nova-sprint verb: nexus-sprint ends one itself at 10 minutes (tools/sprint kDeadline).
    'nexus-sprint': {'*': 615},
};

/** How long the driver waits for a call of `helper` (s). */
export function helperWait(helper: string, action: string): number {
    const calls = kLongCalls[basename(helper)];
    return calls?.[action] ?? calls?.['*'] ?? 15;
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

export async function callHelper(helper: string, args: unknown, ...context: string[]) {
    const body = JSON.stringify(args);
    if (Buffer.byteLength(body) > 1024 * 1024)
        return {isError: true, content: [{type: 'text' as const, text: 'Tool request exceeds 1 MiB'}]};
    const action = ((args ?? {}) as {action?: string}).action ?? '';
    const timeout = helperWait(helper, action) * 1000;
    return await new Promise<{isError: boolean; content: {type: 'text'; text: string}[]}>(resolve => {
        const child = execFile(helper, ['mcp-call', ...context], {env: {}, timeout, maxBuffer: 4 * 1024 * 1024},
            (error, stdout, stderr) => {
                // The driver's standard error is the server's log (src/server/drivers.cpp spawns it inheriting 2).
                const code = error ? (typeof error.code === 'number' ? error.code : error.signal ?? 'error') : 0;
                process.stderr.write(logLine(helper, args, code) + '\n');
                // nexus-sprint puts nova-secrets exec's line on stderr; nexus_secrets exec reports it to the AI on purpose.
                const rest = basename(helper) === 'nexus-sprint' ? startedLines(helper, stderr, line => process.stderr.write(line + '\n')) : stderr;
                resolve({isError: Boolean(error), content: [
                    {type: 'text', text: error ? rest.trim() || 'Tool helper failed' : stdout}]});
            });
        child.stdin?.on('error', () => { /* execFile reports the exit status */ });
        child.stdin?.end(body);
    });
}
