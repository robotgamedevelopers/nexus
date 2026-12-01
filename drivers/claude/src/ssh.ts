// nexus_ssh: a command on a fleet machine, or a copy between the AI's home and one, run by the account's nexus-secrets
// helper (tools/secrets/ssh.go) outside the AI's sandbox, with the server login's own ssh setup. The AI never holds a
// key, a known_hosts or an ssh config. The same tool, and the same one implementation, as the rpc driver's
// (drivers/rpc/nexus_rpc/broker_tools.py): the helper reads the fleet from the registry, refuses this machine and any
// machine not in it, and reaches the home, the session's directory, only through checked descriptors.

import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {callHelper} from './tool-helper.js';
import type {VaultContext} from './vault.js';

export const kSshDescription = 'Run a command on a fleet machine by its ssh name (run), or copy a file from your home to one ' +
    '(copy_to) or from one into your home (copy_from).';

export type HelperCall = typeof callHelper;

export function sshTool(getContext: () => VaultContext | undefined, call: HelperCall = callHelper) {
    return tool('nexus_ssh', kSshDescription, {
        action: z.enum(['run', 'copy_to', 'copy_from']),
        host: z.string(),
        command: z.string().optional().describe('For run: the shell command on the machine'),
        path: z.string().optional().describe('For copy_to and copy_from: the file in your home'),
        remote: z.string().optional().describe('For copy_to and copy_from: the path on the machine'),
    }, async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'nexus_ssh needs a named AI session'}]};
        return call(context.helper, {action: 'ssh', ssh: args}, context.store, ...(context.project ? [context.project] : []));
    });
}
