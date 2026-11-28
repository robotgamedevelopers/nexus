import {execFile} from 'node:child_process';
import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';

export function roadmapTool(getHelper: () => string | undefined) {
    return tool('nexus_roadmap', 'Generate an example roadmap, render Markdown, or check the supplied page for drift. Supply document contents. Save rendered Markdown with your project file tools.', {
        action: z.enum(['example', 'render', 'check']),
        data: z.string().optional().describe('Contents of roadmap.sexp for render or check'),
        page: z.string().optional().describe('Existing Markdown page, including hand-written prose'),
        source: z.string().optional().describe('Relative link from the Markdown page to the source data'),
        evidence: z.record(z.string(), z.string()).optional().describe('Evidence filenames mapped to their contents, applied in filename order'),
    }, async args => {
        const helper = getHelper();
        if (!helper) return {isError: true, content: [{type: 'text' as const, text: 'This server has no roadmap helper'}]};
        const body = JSON.stringify(args);
        if (Buffer.byteLength(body) > 1024 * 1024)
            return {isError: true, content: [{type: 'text' as const, text: 'Roadmap request exceeds 1 MiB'}]};
        return await new Promise<{isError: boolean; content: {type: 'text'; text: string}[]}>(resolve => {
            const child = execFile(helper, ['mcp-call'], {env: {}, timeout: 15000, maxBuffer: 4 * 1024 * 1024},
                (error, stdout, stderr) => { resolve({isError: Boolean(error), content: [
                    {type: 'text', text: error ? stderr.trim() || 'Roadmap helper failed' : stdout}]}); });
            child.stdin?.on('error', () => { /* execFile reports the exit status */ });
            child.stdin?.end(body);
        });
    });
}
