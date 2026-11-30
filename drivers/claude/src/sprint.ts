import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {callHelper} from './tool-helper.js';

/** The server's binding: nexus-sprint, the calling AI and the services.json whose sprint service it runs as. */
export interface SprintContext {helper: string; principal: string; services: string}

/** nova-sprint's verbs an AI runs as a worker or coordinator (tools/sprint/main.go, the authority; it refuses others). */
export const kSprintVerbs = ['next', 'check', 'up', 'hook', 'wake', 'unhook', 'help', 'version', 'take', 'finish', 'read',
    'report', 'release', 'beat', 'show', 'queue', 'stream add', 'stream set', 'stream remove', 'add', 'judge', 'land', 'hold',
    'unhold', 'retire', 'priority', 'drop', 'relink', 'replace', 'policy set', 'policy activate', 'policy show',
    'policy check', 'stop', 'start', 'stats reset', 'identity', 'backup', 'restore', 'clear'] as const;

export function sprintTool(getContext: () => SprintContext | undefined) {
    return tool('nexus_sprint', 'Run a nova-sprint verb as yourself: action is the verb (as `nova-sprint help` lists it, e.g. take, finish, next, land, "stream add"), args the rest of its command line without --as (Nexus adds your name). It runs on the host with the sprint\'s own bus and store access, and returns nova-sprint\'s output and exit status unchanged. If your bus hook started again it hooks you in first and says so. A file argument (a brief, a policy) is an absolute path on this host. stdin is the bus message for wake.', {
        action: z.enum(kSprintVerbs),
        args: z.array(z.string()).max(256).optional().describe('The verb\'s arguments and flags, as nova-sprint help <verb> shows them, without --as'),
        stdin: z.string().optional().describe('The bus message for wake'),
    }, async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'This server has no sprint for the tool to act in'}]};
        return callHelper(context.helper, args, context.principal, context.services);
    });
}
