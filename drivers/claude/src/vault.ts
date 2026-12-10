import {tool} from '@anthropic-ai/claude-agent-sdk';
import {served} from './served.js';
import {callHelper, type SessionToolContext} from './tool-helper.js';

export interface VaultContext extends SessionToolContext {project?: string}

const kVaultNameRe = /^[A-Za-z_][A-Za-z0-9_]{0,127}$/u;

export function vaultTool(
    getContext: () => VaultContext | undefined,
    askVaultSecret?: (name: string) => Promise<string>,
) {
    return tool(...served('nexus_secrets'), async args => {
        const raw = args as Record<string, unknown>;
        if (raw['action'] === 'set' && askVaultSecret !== undefined) {
            for (const k of Object.keys(raw)) {
                if (k !== 'action' && k !== 'name') {
                    return {isError: false, content: [{type: 'text' as const, text: `refused: malformed (unknown field ${k})`}]};
                }
            }
            const name = raw['name'];
            if (typeof name !== 'string' || !kVaultNameRe.test(name)) {
                return {isError: false, content: [{type: 'text' as const, text: 'refused: malformed (name must be 1 to 128 letters, digits or _, not starting with a digit)'}]};
            }
            return {isError: false, content: [{type: 'text' as const, text: await askVaultSecret(name)}]};
        }
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'Account vault unavailable'}]};
        return callHelper('nexus_secrets', context.helper, args, context.store, ...(context.project ? [context.project] : []));
    });
}
