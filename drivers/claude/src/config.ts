import {tool} from '@anthropic-ai/claude-agent-sdk';
import {served} from './served.js';
import type {ReserveContext} from './reserve.js';
import {callHelper} from './tool-helper.js';

export interface ConfigContext extends ReserveContext { project?: string; scope?: string }

export function configTool(getContext: () => ConfigContext | undefined) {
    return tool(...served('nexus_config'), async args => {
        const context = getContext();
        if (!context?.principal) return {isError: true, content: [{type: 'text' as const, text: 'Fleet inventory unavailable'}]};
        return callHelper('nexus_config', context.helper, args, context.store, context.principal, ...(context.project ? [context.project] : []), ...(context.project && context.scope ? [context.scope] : []));
    });
}
