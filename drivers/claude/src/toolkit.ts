import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {callHelper} from './tool-helper.js';

export function toolkitTool(getHelper: () => string | undefined) {
    return tool('nexus_tools', 'Find every Nexus tool: help with no tool lists every nova-tools and nova-sprint verb by family with the nexus_* tool that runs it; help with a tool (a family) gives its manual, with name one verb\'s. Compare upstream verbs with installed Nexus operations (catalog). Read an upstream manual, inspect fleet plays or the configuration schema, preview a named fleet play with plan, or check the packaged controller or host sandbox.', {
        action: z.enum(['catalog', 'help', 'plays', 'show', 'schema', 'plan', 'check', 'probe']),
        tool: z.enum(['bus','cairn','config','fleet','go-cache-clean','reserve','roadmap','sandbox','secrets','sprint']).optional().describe('A family (a nova-* command); left out with help, the whole catalog'),
        name: z.string().optional().describe('Exact verb, help topic or bundled fleet play name'),
    }, async args => {
        const helper = getHelper();
        if (!helper) return {isError: true, content: [{type: 'text' as const, text: 'Toolkit unavailable'}]};
        return callHelper(helper, args);
    });
}
