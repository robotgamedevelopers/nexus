import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {callHelper} from './tool-helper.js';

export interface CairnContext {helper: string; store: string}

export function cairnTool(getContext: () => CairnContext | undefined) {
    return tool('nexus_cairn', 'Keep and search private notes for this Nexus session. Append with a stable entry ID, read its exact text with receipt, list recent IDs with index, or search by keywords.', {
        action: z.enum(['append', 'receipt', 'index', 'search']),
        entry: z.string().optional().describe('Note ID for append or receipt'),
        text: z.string().optional().describe('Exact note text to save with append'),
        query: z.string().optional().describe('Keywords for search'),
        limit: z.number().int().min(1).max(100).optional().describe('Maximum index or search results (default 20)'),
    }, async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'Session notes unavailable'}]};
        return callHelper(context.helper, args, context.store);
    });
}
