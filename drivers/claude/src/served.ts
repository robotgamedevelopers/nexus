// The Nexus MCP tools' schemas, from their one definition: drivers/rpc/nexus_rpc/tools.json, which the build copies
// beside this module (package.json "build"), as the rpc driver reads it (nexus_rpc/served.py). A tool's name,
// description and inputSchema are written there and nowhere else (test/unit/served.test.ts refuses a second copy here);
// every pattern in it is checked on every pull request by the harnesses' validators (.github/tool-schemas.sh). A key with a dot (nexus_bus_send.peer) is a
// variant of the tool named before the dot. A tool the driver runs a program for has its timeoutSeconds there too: by
// action, "*" for every other (roadmap t-mn-11).

import { readFileSync } from 'node:fs';

import { z } from 'zod';

interface ToolSpec { description: string; timeoutFrom?: string; timeoutSeconds?: Record<string, number>; timeoutArg?: { default: number; margin: number }; inputSchema: Record<string, unknown> }

const kTools = JSON.parse(readFileSync(new URL('tools.json', import.meta.url), 'utf8')) as Record<string, ToolSpec>;

// Resolve the same direct timeoutArg references as nexus_rpc/served.py before advertising any tools.
for (const [key, spec] of Object.entries(kTools)) {
    if (spec.timeoutFrom !== undefined) {
        const source = kTools[spec.timeoutFrom];
        if (!source?.timeoutArg || source.timeoutFrom !== undefined || spec.timeoutArg || spec.timeoutSeconds)
            throw new Error(`tools.json needs one direct timeout source for ${key}`);
        spec.timeoutArg = source.timeoutArg;
    }
    if (spec.timeoutArg && !spec.timeoutSeconds) {
        spec.timeoutSeconds = {'*': spec.timeoutArg.default + spec.timeoutArg.margin};
        const props = spec.inputSchema['properties'] as {timeoutSeconds: {description: string}};
        props.timeoutSeconds.description = props.timeoutSeconds.description.replace('{default}', String(spec.timeoutArg.default));
    }
}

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

/** The default and the margin of tool `key`'s timeoutSeconds argument (s), as tools.json's timeoutArg says: what a call
 * gets when the AI names none, and how much longer than the call's own seconds the driver waits for what runs it
 * (roadmap t-fh-own-timeout). There is no ceiling (Glenn, 2026-12-05: "A tool timeout should be whatever length of time
 * you want to set. There doesn't need to be a limit."). */
export function servedLever(key: string): { default: number; margin: number } {
    const arg = kTools[key]?.timeoutArg;
    if (arg === undefined) throw new Error(`tools.json gives ${key} no timeoutArg`);
    return arg;
}

/** The words for a timeoutSeconds that is no whole number of seconds from `lowest` up. */
export const timeoutWords = (lowest = 1): string =>
    `timeoutSeconds is a whole number of seconds, ${lowest} or more (any length you want; there is no upper limit).`;

/** The AI's timeoutSeconds: `fallback` when it names none, the value when it is a whole number of seconds from `lowest`
 * up, of any size, and undefined for anything else (the caller refuses it with timeoutWords). */
export function servedSeconds(value: unknown, fallback: number, lowest = 1): number | undefined {
    if (value === undefined || value === null) return fallback;
    return typeof value === 'number' && Number.isInteger(value) && value >= lowest ? value : undefined;
}

/** The longest one JavaScript timer holds (ms, about 24.8 days); a longer delay fires at once, so `later` sets it again
 * for what is left. It is also the most the Claude SDK's MCP server can wait for a tool (its per-server timeout is one
 * such timer): the harness's own limit, which nexus cannot raise. */
export const kTimerMaxMs = 2 ** 31 - 1;

/** setTimeout for any length (ms, Infinity too): set again for what is left past kTimerMaxMs. `set` is the seam a test
 * fills. Returns how to cancel it. */
export function later(fire: () => void, ms: number, set: (f: () => void, ms: number) => unknown = setTimeout): () => void {
    let handle: unknown, cancelled = false;
    const arm = (left: number): void => {
        handle = set(() => { if (cancelled) return; if (left > kTimerMaxMs) arm(left - kTimerMaxMs); else fire(); }, Math.min(left, kTimerMaxMs));
    };
    arm(ms);
    return () => { cancelled = true; clearTimeout(handle as ReturnType<typeof setTimeout>); };
}

/** How long the driver waits for a call of `key` (s): tools.json's timeoutSeconds for its action, or the call's own
 * timeoutSeconds and the tool's margin when that is longer, so what runs the call answers first. */
export function servedWait(key: string, args: unknown): number {
    const given = (args ?? {}) as { action?: unknown; timeoutSeconds?: unknown };
    const bound = servedTimeout(key, typeof given.action === 'string' ? given.action : undefined);
    const arg = kTools[key]?.timeoutArg;
    const asked = given.timeoutSeconds;
    return arg && typeof asked === 'number' && Number.isInteger(asked) && asked > 0 ? Math.max(bound, asked + arg.margin) : bound;
}
