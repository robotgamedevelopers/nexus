import {tool} from '@anthropic-ai/claude-agent-sdk';
import {served} from './served.js';
import {callHelper, type SessionToolContext} from './tool-helper.js';

export interface ReserveContext extends SessionToolContext {principal?: string; project?: string}

export function reserveTool(getContext: () => ReserveContext | undefined) {
    return tool(...served('nexus_reserve'), async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'Reservations unavailable'}]};
        return callHelper('nexus_reserve', context.helper, args, context.store, ...(context.principal ? [context.principal] : []), ...(context.project && context.principal ? [context.project] : []));
    });
}
