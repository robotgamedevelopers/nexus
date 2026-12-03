import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {callHelper, type SessionToolContext} from './tool-helper.js';

export function cairnTool(getContext: () => SessionToolContext | undefined) {
    return tool('nexus_cairn', 'Keep and search private notes for this nexus session. Append with a stable entry ID, read its exact text with receipt, list recent IDs with index, or search by keywords. When your home keeps its own cairns, notes go there (session nexus-<id>), search covers every session you kept, and import copies in this session\'s notes nexus held before.', {
        action: z.enum(['append', 'receipt', 'index', 'search', 'open', 'stats', 'check', 'verify', 'document-search', 'self-talk', 'version', 'import']),
        files: z.record(z.string(), z.string()).optional().describe('Relative Markdown filenames mapped to document text for inspection'),
        links: z.enum(['gate','info']).optional(),
        coverage: z.array(z.string()).optional(),
        frontmatter: z.array(z.string()).optional(),
        exclude: z.array(z.string()).optional(),
        exempt: z.array(z.string()).optional(),
        entry: z.string().optional().describe('Note ID for append or receipt'),
        text: z.string().optional().describe('Exact note or draft text for append, check or self-talk'),
        query: z.string().optional().describe('Keywords for search'),
        limit: z.number().int().min(1).max(100).optional().describe('Maximum index or search results (default 20)'),
    }, async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'Session notes unavailable'}]};
        return callHelper(context.helper, args, context.store, ...(context.args ?? []));
    });
}
