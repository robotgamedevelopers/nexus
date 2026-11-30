import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {callHelper} from './tool-helper.js';
import type {VaultContext} from './vault.js';

export const kRegistryDescription = "nova-config: the fleet's registry of machines, services, friends, harnesses, providers, " +
    'models and rented machines, and its history. Give nova-config\'s arguments in args, e.g. ["machine", "list", "--json"], ' +
    '["rented", "set", "box", "--return_by", "2026-12-01T00:00:00Z"] or ["history", "--max", "20"]; ["help"] lists every ' +
    "verb. Writes are recorded under your name. The output and exit status are nova-config's own.";

/** nova-config inside Nexus, through the account's secrets helper (tools/secrets/registry.go). */
export function registryTool(getContext: () => VaultContext | undefined) {
    return tool('nexus_registry', kRegistryDescription, {
        args: z.array(z.string()).min(1).describe("nova-config's arguments"),
        timeoutSeconds: z.number().int().min(1).max(600).optional(),
    }, async args => {
        const context = getContext();
        if (!context) return {isError: true, content: [{type: 'text' as const, text: 'The registry needs a named AI session'}]};
        return callHelper(context.helper, {...args, action: 'registry'}, context.store, ...(context.project ? [context.project] : []));
    });
}
