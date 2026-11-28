import {execFile} from 'node:child_process';

export interface SessionToolContext {helper: string; store: string}

export async function callHelper(helper: string, args: unknown, ...context: string[]) {
    const body = JSON.stringify(args);
    if (Buffer.byteLength(body) > 1024 * 1024)
        return {isError: true, content: [{type: 'text' as const, text: 'Tool request exceeds 1 MiB'}]};
    return await new Promise<{isError: boolean; content: {type: 'text'; text: string}[]}>(resolve => {
        const child = execFile(helper, ['mcp-call', ...context], {env: {}, timeout: 15000, maxBuffer: 4 * 1024 * 1024},
            (error, stdout, stderr) => { resolve({isError: Boolean(error), content: [
                {type: 'text', text: error ? stderr.trim() || 'Tool helper failed' : stdout}]}); });
        child.stdin?.on('error', () => { /* execFile reports the exit status */ });
        child.stdin?.end(body);
    });
}
