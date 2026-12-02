import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import {callHelper} from './tool-helper.js';
import type {VaultContext} from './vault.js';

export const kRegistryDescription = "nova-config: the fleet's registry of machines, services, friends, harnesses, providers, " +
    'models and rented machines, and its history. Give nova-config\'s arguments in args, e.g. ["machine", "list", "--json"], ' +
    '["rented", "set", "box", "--return_by", "2026-12-01T00:00:00Z"] or ["history", "--max", "20"]; ["help"] lists every ' +
    "verb. Every AI may read: help, schema, inventory, history, <kind> list, <kind> show (friend watch streams, so it is refused: list again instead). inventory alone " +
    'answers a small summary (each group and its hosts); ["inventory", "--group", <group>] or ["inventory", "--hosts", "a,b"] ' +
    'answers with just those hosts\' variables, ["inventory", "--host", <name>] is one host\'s, and ["inventory", "--list"] is ' +
    "the whole inventory (over 100 KB). A write (add, set, " +
    'remove) needs the admin mark or the registry.<kind>.<op> capability, and is recorded under your name; --pg, --actor and ' +
    "--output are set by Nexus. The output and exit status are nova-config's own.";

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
