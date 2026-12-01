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
    '(copy_to) or from one into your home (copy_from). Your shell has no ssh and no key: this is how you reach the fleet. ' +
    'A directory goes as one file: tar czf it in your home, copy_to, then run tar xzf on the machine. A run ends at 10 ' +
    'minutes and returns the first 128 KiB of output, so for longer work start it detached, run "nohup sh -c \'<work>\' ' +
    '> ~/job.log 2>&1 < /dev/null &", then follow it with run "tail -n 50 ~/job.log". A script written to ssh to the ' +
    'machine it works on (calibration/bench.sh <bench> ...) runs whole on that machine with ssh_here: copy your checkout ' +
    'there and run the script.';

export const kSshHereDescription = 'For run: ssh inside the command to this same machine runs there as a local command ' +
    '(same input, same exit); ssh to any other machine is refused';

export type HelperCall = typeof callHelper;

export function sshTool(getContext: () => VaultContext | undefined, call: HelperCall = callHelper) {
    return tool('nexus_ssh', kSshDescription, {
        action: z.enum(['run', 'copy_to', 'copy_from']),
        host: z.string(),
        command: z.string().optional().describe('For run: the shell command on the machine'),
        path: z.string().optional().describe('For copy_to and copy_from: the file in your home'),
        remote: z.string().optional().describe('For copy_to and copy_from: the path on the machine'),
        ssh_here: z.boolean().optional().describe(kSshHereDescription),
    }, async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'nexus_ssh needs a named AI session'}]};
        return call(context.helper, {action: 'ssh', ssh: args}, context.store, ...(context.project ? [context.project] : []));
    });
}
