import {tool} from '@anthropic-ai/claude-agent-sdk';
import {served} from './served.js';
import {callers as sessionCallers, type Callers} from './callers.js';
import {callHelper, type SessionToolContext} from './tool-helper.js';

export interface VaultContext extends SessionToolContext {project?: string}

export function vaultTool(getContext: () => VaultContext | undefined, callers: Callers = sessionCallers) {
    return tool(...served('nexus_secrets'), async (args, extra) => {
        // Who made the call, from Claude's own stamp on it (callers.ts), taken even when the call goes no further.
        const caller = callers.take(extra);
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'Account vault unavailable'}]};
        return callHelper('nexus_secrets', context.helper, args, context.store,
            ...(context.project ? [context.project] : []), caller);
    });
}
