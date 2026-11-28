import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {callHelper, type SessionToolContext} from './tool-helper.js';

export interface ReserveContext extends SessionToolContext {principal?: string}

export function reserveTool(getContext: () => ReserveContext | undefined) {
    return tool('nexus_reserve', 'Coordinate cooperating builds and profiling on this Nexus host. Acquire before starting work. If busy, wait and try again. Renew before expiry or release with your lease token. One reservation per session.', {
        action: z.enum(['status', 'acquire', 'renew', 'release', 'set']),
        slots: z.number().int().min(1).max(1024).optional().describe('Host capacity for set (explicit reserve.set grant required)'),
        minutes: z.number().int().min(1).max(120).optional().describe('Lease duration on acquire or renew (default 15 minutes)'),
        exclusive: z.boolean().optional().describe('Acquire the whole host pool for a profiling run'),
        lease: z.string().optional().describe('Token from your_lease for renew or release'),
    }, async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'Reservations unavailable'}]};
        return callHelper(context.helper, args, context.store, ...(context.principal ? [context.principal] : []));
    });
}
