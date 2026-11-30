import {execFile} from 'node:child_process';
import {basename} from 'node:path';

export interface SessionToolContext {helper: string; store: string}

/** The server log's line for one tool call: the helper, its action and its exit, never an argument's value. */
export function logLine(helper: string, args: unknown, code: number | string): string {
    const action = ((args ?? {}) as {action?: unknown}).action;
    const shown = typeof action === 'string' && /^[a-z][a-z -]{0,39}$/u.test(action) ? action : '-';
    return `nexus-mcp: ${basename(helper)} ${shown} exit ${code}`;
}

export async function callHelper(helper: string, args: unknown, ...context: string[]) {
    const body = JSON.stringify(args);
    if (Buffer.byteLength(body) > 1024 * 1024)
        return {isError: true, content: [{type: 'text' as const, text: 'Tool request exceeds 1 MiB'}]};
    const action = ((args ?? {}) as {action?: string}).action;
    const timeout = (action === 'sandbox' || action === 'run') && helper.endsWith('/nexus-reserve') ? 10815000 : 15000;
    return await new Promise<{isError: boolean; content: {type: 'text'; text: string}[]}>(resolve => {
        const child = execFile(helper, ['mcp-call', ...context], {env: {}, timeout, maxBuffer: 4 * 1024 * 1024},
            (error, stdout, stderr) => {
                // The driver's standard error is the server's log (src/server/drivers.cpp spawns it inheriting 2).
                const code = error ? (typeof error.code === 'number' ? error.code : error.signal ?? 'error') : 0;
                process.stderr.write(logLine(helper, args, code) + '\n');
                resolve({isError: Boolean(error), content: [
                    {type: 'text', text: error ? stderr.trim() || 'Tool helper failed' : stdout}]});
            });
        child.stdin?.on('error', () => { /* execFile reports the exit status */ });
        child.stdin?.end(body);
    });
}
