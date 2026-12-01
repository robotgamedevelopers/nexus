import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import type {ReserveContext} from './reserve.js';
import {callHelper} from './tool-helper.js';

export interface ConfigContext extends ReserveContext { project?: string; scope?: string }

/** Which store: this server's own fleet-config, never the fleet's registry (nexus_registry, kRegistryDescription). */
export const kConfigDescription = 'This Nexus server\'s own fleet records (fleet-config, a store in the server\'s directory), not the fleet\'s registry: nova-config\'s machines, friends and the rest are nexus_registry\'s. Query fleet records or change one with an explicit capability. Use a kind (machine, service, friend, harness, model, provider, rented) followed by list, show, add, set or remove. Run operator-defined fleet jobs with action fleet apply, fleet status, or fleet cancel. Supply name (profile) and a unique runId; reuse the ID to retry. Use fleet targets to list approval digests for the inventory. Also supports fleet commit-guard (name is HEAD, a commit hash or a commit range in the session project), fleet rented (hourly costs and overdue rentals), history, inventory and friend watch (current directory).';

export function configTool(getContext: () => ConfigContext | undefined) {
    return tool('nexus_config', kConfigDescription, {
        action: z.string(),
        runId: z.string().optional(),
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
        return callHelper(context.helper, args, context.store, context.principal, ...(context.project ? [context.project] : []), ...(context.project && context.scope ? [context.scope] : []));
    });
}
