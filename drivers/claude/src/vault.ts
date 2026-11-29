import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {callHelper, type SessionToolContext} from './tool-helper.js';

export function vaultTool(getContext: () => SessionToolContext | undefined) {
    return tool('nexus_secrets', "Use the selected account's vault. List names, request human entry, or use authorized seat, grant and named job operations.", {
        action: z.enum(['names', 'init', 'seat add', 'seat list', 'seat remove', 'set', 'grant', 'exec']),
        name: z.string().optional(),
        seat: z.string().optional(),
        publicKey: z.string().optional(),
        names: z.array(z.string()).optional(),
    }, async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'Account vault unavailable'}]};
        return callHelper(context.helper, args, context.store);
    });
}
