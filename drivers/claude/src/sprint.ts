import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {callHelper} from './tool-helper.js';

/** The server's binding: nexus-sprint, the calling AI and the services.json whose sprint service it runs as; the
 * driver's own: the AI's directory (its --cwd) and ais.json's admin mark (--no-sandbox). */
export interface SprintContext {helper: string; principal: string; services: string; project?: string; admin?: boolean}

/** A nova-sprint verb: one to three lowercase words, as `nova-sprint help` lists them (tools/sprint/main.go, the
 * authority, refuses the server's service verbs; nova-sprint refuses a verb it does not know). */
export const kSprintVerb = /^(?!(?:run|worker|dash)(?: |$))[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$/u;

/** nexus-sprint's context: [--admin] <AI> <services.json> [<the AI's directory>]. */
export function sprintContext(context: SprintContext): string[] {
    return [...(context.admin ? ['--admin'] : []), context.principal, context.services, ...(context.project ? [context.project] : [])];
}

export function sprintTool(getContext: () => SprintContext | undefined) {
    return tool('nexus_sprint', 'Run a nova-sprint verb as yourself: action is the verb (any verb `nova-sprint help` lists, e.g. take, finish, next, land, "stream add"; run, worker and dash are the server\'s services), args the rest of its command line (Nexus adds --as with your name: an --as naming you, as a next: line gives it, is dropped, and one naming anyone else is refused). It runs on the host with the sprint\'s own bus and store access, and returns nova-sprint\'s output and exit status unchanged. If your bus hook started again it hooks you in again, in the role you hooked in with through Nexus, for a verb that acts (never a read), and says so; it never hooks you in if you have not hooked in yourself (use the hook action). up and restore run without the store\'s passwords, in a run of their own that outlives the call: if one is still running when the call returns, call the same verb again to see how it stands and, once it has ended, its output and exit status. A file argument (a brief, a policy, a backup directory) is a path inside your own directory; a relative one is taken from it. stdin is the bus message for wake.', {
        action: z.string().regex(kSprintVerb),
        args: z.array(z.string()).max(256).optional().describe('The verb\'s arguments and flags, as nova-sprint help <verb> shows them, without --as'),
        stdin: z.string().optional().describe('The bus message for wake'),
    }, async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'This server has no sprint for the tool to act in'}]};
        return callHelper(context.helper, args, ...sprintContext(context));
    });
}
