import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {callHelper} from './tool-helper.js';

export function toolkitTool(getHelper: () => string | undefined) {
    return tool('nexus_tools', 'Compare upstream verbs with installed Nexus operations. Read an upstream manual, inspect fleet plays or the configuration schema, preview a named fleet play with plan, or check the packaged controller or host sandbox.', {
        action: z.enum(['catalog', 'help', 'plays', 'show', 'schema', 'plan', 'check', 'probe']),
        tool: z.enum(['bus','cairn','config','fleet','reserve','roadmap','sandbox','secrets','sprint']).optional(),
        name: z.string().optional().describe('Exact verb, help topic or bundled fleet play name'),
    }, async args => {
        const helper = getHelper();
        if (!helper) return {isError: true, content: [{type: 'text' as const, text: 'Toolkit unavailable'}]};
        return callHelper(helper, args);
    });
}
