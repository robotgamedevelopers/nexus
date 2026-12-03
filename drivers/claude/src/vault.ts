import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {callHelper, type SessionToolContext} from './tool-helper.js';

export interface VaultContext extends SessionToolContext {project?: string}

export const kVaultDescription = "Use the account's secrets. exec is nova-secrets exec: it runs command (an argv) on the nexus server, in the " +
    "session's directory or cwd, with only the secrets named in only added to its environment, and returns what it printed " +
    'with each value it printed as-is replaced by its name, then SECRETS EXEC EXIT <status>. exec with command needs the ' +
    'secrets.exec capability: the admin AI has it; another AI only when the operator grants it. Also: list names, ' +
    'request human entry (set), and seat, grant and named job (name) operations.';

export function vaultTool(getContext: () => VaultContext | undefined) {
    return tool('nexus_secrets', kVaultDescription, {
        action: z.enum(['names', 'init', 'seat add', 'seat list', 'seat remove', 'set', 'grant', 'exec']),
        name: z.string().optional(),
        seat: z.string().optional(),
        publicKey: z.string().optional(),
        names: z.array(z.string()).optional(),
        only: z.array(z.string()).optional().describe('exec: the secret names to hand the command'),
        command: z.array(z.string()).min(1).optional().describe('exec: the command and its arguments'),
        cwd: z.string().optional().describe("exec: an absolute directory to run in; the session's by default"),
        timeoutSeconds: z.number().int().min(1).max(600).optional().describe('exec: stop the command after this long (default 120)'),
    }, async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'Account vault unavailable'}]};
        return callHelper(context.helper, args, context.store, ...(context.project ? [context.project] : []));
    });
}
