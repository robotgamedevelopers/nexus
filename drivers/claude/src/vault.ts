import {tool} from '@anthropic-ai/claude-agent-sdk';
import {served} from './served.js';
import {callHelper, type SessionToolContext} from './tool-helper.js';

export interface VaultContext extends SessionToolContext {project?: string}

export function vaultTool(getContext: () => VaultContext | undefined) {
    return tool(...served('nexus_secrets'), async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'Account vault unavailable'}]};
        return callHelper('nexus_secrets', context.helper, args, context.store, ...(context.project ? [context.project] : []));
    });
}
