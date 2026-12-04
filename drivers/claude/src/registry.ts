import {tool} from '@anthropic-ai/claude-agent-sdk';
import {served} from './served.js';
import {callHelper} from './tool-helper.js';
import type {VaultContext} from './vault.js';

/** nova-config inside Nexus, through the account's secrets helper (tools/secrets/registry.go). */
export function registryTool(getContext: () => VaultContext | undefined) {
    return tool(...served('nexus_registry'), async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'The registry needs a named AI session'}]};
        return callHelper('nexus_registry', context.helper, {...args, action: 'registry'}, context.store, ...(context.project ? [context.project] : []));
    });
}
