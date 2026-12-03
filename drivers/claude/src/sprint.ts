import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {callHelper} from './tool-helper.js';

/** The server's binding: nexus-sprint, the calling AI and the services.json whose sprint service it runs as; the
 * driver's own: the AI's directory (its --cwd) and ais.json's admin mark (--no-sandbox). */
export interface SprintContext {helper: string; principal: string; services: string; project?: string; admin?: boolean}

/** A nova-sprint verb: one to three lowercase words, as `nova-sprint help` lists them (tools/sprint/main.go, the
 * authority, refuses the server's service verbs; nova-sprint refuses a verb it does not know). The pattern is
 * advertised in the tool's schema, which every schema check compiles with Go's regexp (RE2: no lookaround,
 * tools/schemacheck), so the service verbs are refused apart, by kServiceVerb, which the schema never shows. */
export const kSprintVerb = /^[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$/u;
/** The server's service verbs (run, worker, dash), never an AI's to run. */
export const kServiceVerb = /^(?:run|worker|dash)(?: |$)/u;

/** nexus-sprint's context: [--admin] <AI> <services.json> [<the AI's directory>]. */
export function sprintContext(context: SprintContext): string[] {
    return [...(context.admin ? ['--admin'] : []), context.principal, context.services, ...(context.project ? [context.project] : [])];
}

export function sprintTool(getContext: () => SprintContext | undefined) {
    return tool('nexus_sprint', 'Run a nova-sprint verb as yourself: action is the verb (any verb `nova-sprint help` lists, e.g. take, finish, next, land, "stream add"; run, worker and dash are the server\'s services), args the rest of its command line without --as (nexus adds your name). It runs on the host with the sprint\'s own bus and store access, and returns nova-sprint\'s output and exit status unchanged. It runs only the verb you ask for and never hooks you in, takes a seat or picks a role for you, and keeps a hook you made, in its role, when nexus starts your bus hook again (a server restart): when a verb needs your sprint hook and yours is not current (you unhooked), it is refused with the hook call to make yourself if you mean to act; show, queue, check and next need no hook. A file argument (a brief, a policy, a backup directory) is a path inside your own directory; a relative one is taken from it. stdin is the bus message for wake. show (no record) and queue return a summary unless full is true; identity with no flags reads the sprint\'s identity for any AI.', {
        action: z.string().regex(kSprintVerb).refine((v) => !kServiceVerb.test(v), 'run, worker and dash are the server\'s services'),
        args: z.array(z.string()).max(256).optional().describe('The verb\'s arguments and flags, as nova-sprint help <verb> shows them, without --as'),
        stdin: z.string().optional().describe('The bus message for wake'),
        full: z.boolean().optional().describe('show and queue: return nova-sprint\'s whole output; without it they return a summary of at most 16 KB'),
    }, async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'This server has no sprint for the tool to act in'}]};
        return callHelper(context.helper, args, ...sprintContext(context));
    });
}
