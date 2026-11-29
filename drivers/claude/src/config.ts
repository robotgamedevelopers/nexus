import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import type {ReserveContext} from './reserve.js';
import {callHelper} from './tool-helper.js';

export function configTool(getContext: () => ReserveContext | undefined) {
    return tool('nexus_config', 'Query fleet records or change one with an explicit capability. Use a kind (machine, service, friend, harness, model, provider, rented) followed by list, show, add, set or remove. Also supports fleet rented (hourly costs and overdue rentals), history, inventory and friend watch (current directory).', {
        action: z.string(),
        kind: z.string().optional(),
        name: z.string().optional(),
        fields: z.record(z.string(), z.string()).optional(),
        reason: z.string().optional(),
        since: z.string().optional(),
        limit: z.number().int().nonnegative().optional(),
        after: z.number().int().nonnegative().optional(),
        waitSeconds: z.number().int().min(0).max(8).optional(),
        dryRun: z.boolean().optional(),
    }, async args => {
        const context = getContext();
        if (!context?.principal) return {isError: true, content: [{type: 'text' as const, text: 'Fleet inventory unavailable'}]};
        return callHelper(context.helper, args, context.store, context.principal);
    });
}
