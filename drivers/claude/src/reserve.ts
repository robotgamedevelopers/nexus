import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {callHelper, type SessionToolContext} from './tool-helper.js';

export interface ReserveContext extends SessionToolContext {principal?: string; project?: string}

export function reserveTool(getContext: () => ReserveContext | undefined) {
    return tool('nexus_reserve', 'Coordinate cooperating builds and profiling on this nexus host, in the nexus server\'s own pool (nova-reserve in a shell keeps a separate one; they do not exclude each other). Acquire before starting work. If busy, wait and try again. Renew before expiry or release, with lease set to your_lease.lease. Run an argv in the bound project with run (reserved) or sandbox (unreserved), without network. Every AI may run; the packaged wall is the gate. slots is the number of slots to take on acquire or run (default 1; the capacity belongs to the host, set with set). A run returns the exit code of the command; no slot within waitSeconds is a distinct error (helper exit 75, a no-slot line).', {
        action: z.enum(['status', 'acquire', 'renew', 'release', 'set', 'run', 'sandbox']),
        slots: z.number().int().min(1).max(1024).optional().describe('Slots to take on acquire or run (default 1, up to the host capacity); the host capacity itself for set (explicit reserve.set grant required)'),
        argv: z.array(z.string()).min(1).optional(),
        seconds: z.number().int().min(1).max(7200).optional(),
        waitSeconds: z.number().int().min(0).max(3600).optional(),
        minutes: z.number().int().min(1).max(120).optional().describe('Lease duration on acquire or renew (default 15 minutes)'),
        exclusive: z.boolean().optional().describe('Acquire the whole host pool for a profiling run'),
        lease: z.string().optional().describe('your_lease.lease from acquire, for renew or release'),
    }, async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'Reservations unavailable'}]};
        return callHelper(context.helper, args, context.store, ...(context.principal ? [context.principal] : []), ...(context.project && context.principal ? [context.project] : []));
    });
}
