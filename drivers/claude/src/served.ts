// The Nexus MCP tools' schemas, from their one definition: drivers/rpc/nexus_rpc/tools.json, which the build copies
// beside this module (package.json "build"), as the rpc driver reads it (nexus_rpc/served.py). A tool's name,
// description and inputSchema are written there and nowhere else (test/unit/served.test.ts refuses a second copy here);
// every pattern in it is checked on every pull request by the harnesses' validators (.github/tool-schemas.sh). A key with a dot (nexus_bus_send.peer) is a
// variant of the tool named before the dot. A tool the driver runs a program for has its timeoutSeconds there too: by
// action, "*" for every other (roadmap t-mn-11).

import { readFileSync } from 'node:fs';

import { z } from 'zod';

interface ToolSpec { description: string; timeoutSeconds?: Record<string, number>; timeoutArg?: { default: number; max: number }; inputSchema: Record<string, unknown> }

const kTools = JSON.parse(readFileSync(new URL('tools.json', import.meta.url), 'utf8')) as Record<string, ToolSpec>;

/** Every key tools.json defines. */
export const servedKeys = (): string[] => Object.keys(kTools);

/** A handler's arguments are as the schema allows; a handler that reads them names their type where it reads them. */
export type ServedShape = Record<string, z.ZodType>;

/** tool()'s first three arguments for `key`: the name, the description and the input shape, made from tools.json. */
export function served(key: string): [string, string, ServedShape] {
    const spec = kTools[key];
    if (!spec) throw new Error(`tools.json defines no tool ${key}`);
    const schema = z.fromJSONSchema(spec.inputSchema);
    if (!(schema instanceof z.ZodObject)) throw new Error(`tools.json: ${key}'s inputSchema is not an object`);
    return [key.split('.')[0] ?? key, spec.description, schema.shape];
}

/** How long a call of tool `key` with `action` may run (s), as tools.json says. */
export function servedTimeout(key: string, action?: string): number {
    const limits = kTools[key]?.timeoutSeconds;
    const seconds = (action === undefined ? undefined : limits?.[action]) ?? limits?.['*'];
    if (seconds === undefined) throw new Error(`tools.json gives ${key} no timeoutSeconds`);
    return seconds;
}

/** The default and the ceiling of tool `key`'s timeoutSeconds argument (s), as tools.json's timeoutArg says: what a call
 * gets when the AI names none, and the most it may ask for (roadmap t-fh-own-timeout). */
export function servedLever(key: string): { default: number; max: number } {
    const arg = kTools[key]?.timeoutArg;
    if (arg === undefined) throw new Error(`tools.json gives ${key} no timeoutArg`);
    return arg;
}
