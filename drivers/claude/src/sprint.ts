import {tool} from '@anthropic-ai/claude-agent-sdk';
import {served} from './served.js';
import {callHelper} from './tool-helper.js';

/** The server's binding: nexus-sprint, the calling AI and the services.json whose sprint service it runs as; the
 * driver's own: the AI's directory (its --cwd) and ais.json's admin mark (--no-sandbox). */
export interface SprintContext {helper: string; principal: string; services: string; project?: string; admin?: boolean}

/* A nova-sprint verb is one to three lowercase words, as `nova-sprint help` lists them (tools/sprint/sprint.cpp, the
 * authority, refuses the server's service verbs; nova-sprint refuses a verb it does not know). The pattern is
 * advertised in the tool's schema (tools.json), which every schema check compiles with Go's regexp (RE2: no
 * lookaround, tools/schemacheck), so the service verbs are refused apart, by kServiceVerb, which the schema never shows. */
/** The server's service verbs (run, worker, dash), never an AI's to run. */
export const kServiceVerb = /^(?:run|worker|dash)(?: |$)/u;

/** nexus-sprint's context: [--admin] <AI> <services.json> [<the AI's directory>]. */
export function sprintContext(context: SprintContext): string[] {
    return [...(context.admin ? ['--admin'] : []), context.principal, context.services, ...(context.project ? [context.project] : [])];
}

export function sprintTool(getContext: () => SprintContext | undefined) {
    return tool(...served('nexus_sprint'), async args => {
        // The schema's pattern (tools.json) cannot say it under RE2: the service verbs are refused here.
        if (typeof args['action'] !== 'string' || kServiceVerb.test(args['action']))
            return {isError: true, content: [{type: 'text' as const, text: 'run, worker and dash are the server\'s services'}]};
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'This server has no sprint for the tool to act in'}]};
        return callHelper('nexus_sprint', context.helper, args, ...sprintContext(context));
    });
}
