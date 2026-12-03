import {tool} from '@anthropic-ai/claude-agent-sdk';
import {served} from './served.js';
import {callHelper, type SessionToolContext} from './tool-helper.js';

export function cairnTool(getContext: () => SessionToolContext | undefined) {
    return tool(...served('nexus_cairn'), async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'Session notes unavailable'}]};
        return callHelper('nexus_cairn', context.helper, args, context.store, ...(context.args ?? []));
    });
}
