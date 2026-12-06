// The driver's `tools` check step (docs/driver-protocol.md, "Checking that a driver can start"): every tool this
// driver's MCP server can list, with every binding on, has a schema every harness takes. A harness builds its toolbox
// as a session opens, and one tool it refuses ends every session before any turn (2026-12-01: Antigravity refused
// nexus_sprint's lookahead pattern and stopped an AI). So the check an install's canary runs from the new build
// (docs/builds.md, "The canary") sees it before the build is kept. The full conformance (the 2020-12 metaschema, the
// Go MCP SDK, ECMAScript, Python's re) is the tool-schemas CI job's (tools/schemacheck); this is the part a driver can
// say for itself: arguments an object, and every pattern one Go's regexp (RE2) compiles. Nothing is called, started
// or reached: the server is listed over an in-memory transport, and every context it would read is a stand-in that
// is never asked.

import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { InMemoryTransport } from '@modelcontextprotocol/sdk/inMemory.js';

import type { BskyBinding } from './bsky.js';
import { secretMcpServer } from './driver.js';
import type { HouseBinding } from './house.js';
import type { MailBinding } from './mail.js';
import type { SessionOpenBinding } from './session-open.js';

export type Listed = { listing?: string; name: string; description?: string; inputSchema: unknown }[];

const never = (): never => {
    throw new Error('the tools check lists tools and calls none');
};

// A bus sender's grant (bus-sender.ts busSendTool): never dialled here.
const kGrant = 'ada@127.0.0.1:6379';

/** Every tool, with the native bus send (and its legacy fallback), and with the legacy send alone. */
export async function listedTools(): Promise<Listed> {
    const answer = () => Promise.resolve({ receipt: '', error: 'the tools check calls nothing' });
    const ask = () => Promise.resolve('refused: malformed');
    // The ledger tools, nexus_health and the house tools, offered as a server naming "ledger", a source folder and "house" offers
    // them (bus-sender.ts ledgerTools, house.ts offerHouse).
    const house: HouseBinding = { server: () => ({ source: '/x', house: true, ui: true, versionTool: true, discord: true }), watch: () => undefined, call: answer };
    const bsky: BskyBinding = { offered: () => true, watch: () => undefined, call: answer };
    const mail: MailBinding = { server: () => true, watch: () => undefined, call: answer };
    const sessionOpen: SessionOpenBinding = { offered: () => true, watch: () => undefined, call: answer };
    const native = secretMcpServer(ask, kGrant, answer, () => true, () => undefined, never, never, () => undefined,
        never, never, answer, never, never, never, answer, house, () => Promise.resolve('the tools check calls nothing'), undefined, bsky, mail, undefined, sessionOpen);
    const legacy = secretMcpServer(ask, kGrant);
    return [...(await listed(native)).map((t) => ({ listing: 'every-binding', ...t })),
        ...(await listed(legacy)).map((t) => ({ listing: 'legacy-bus', ...t }))];
}

async function listed(mcp: ReturnType<typeof secretMcpServer>): Promise<Listed> {
    const [clientSide, serverSide] = InMemoryTransport.createLinkedPair();
    const client = new Client({ name: 'nexus-tools-check', version: '1' });
    await mcp.instance.connect(serverSide);
    await client.connect(clientSide);
    try {
        const { tools } = await client.listTools();
        return tools.map((t) => ({ name: t.name, description: t.description ?? '', inputSchema: t.inputSchema }));
    } finally {
        await client.close();
        await mcp.instance.close();
    }
}

// What Go's regexp (RE2) lacks: lookaround, atomic groups, backreferences, possessive quantifiers.
const kNotRe2 = [/\(\?[=!]/u, /\(\?<[=!]/u, /\(\?>/u, /(?<!\\)(?:\\\\)*\\[1-9]/u, /(?<!\\)[*+?}]\+/u];

export function refusedByRe2(pattern: string): boolean {
    return kNotRe2.some((construct) => construct.test(pattern));
}

const kMaps = ['properties', 'patternProperties', '$defs', 'definitions', 'dependentSchemas'];
const kSubs = ['items', 'additionalProperties', 'anyOf', 'allOf', 'oneOf', 'prefixItems', 'not', 'propertyNames',
    'contains', 'if', 'then', 'else'];

/** Every pattern in a schema, and every patternProperties key: by keyword, so a property named "pattern" is not. */
export function patterns(schema: unknown): string[] {
    if (!schema || typeof schema !== 'object' || Array.isArray(schema)) return [];
    const s = schema as Record<string, unknown>;
    const found = typeof s['pattern'] === 'string' ? [s['pattern']] : [];
    const props = s['patternProperties'];
    if (props && typeof props === 'object') found.push(...Object.keys(props));
    for (const key of kMaps) {
        const value = s[key];
        if (value && typeof value === 'object') found.push(...Object.values(value).flatMap(patterns));
    }
    for (const key of kSubs) {
        const value = s[key];
        found.push(...(Array.isArray(value) ? value.flatMap(patterns) : patterns(value)));
    }
    return found;
}

/** One line for each tool a harness would refuse, naming the tool and why; empty when every one is taken. */
export function toolProblems(tools: Listed): string[] {
    const found: string[] = [];
    for (const t of tools) {
        const schema = t.inputSchema as { type?: unknown } | undefined;
        if (!schema || typeof schema !== 'object' || schema.type !== 'object') {
            found.push(`${t.name}: its arguments are not an object`);
            continue;
        }
        const bad = patterns(schema).find(refusedByRe2);
        if (bad !== undefined) found.push(`${t.name}: the pattern ${JSON.stringify(bad)} uses what Go's regexp lacks`);
    }
    return found;
}
