// Prints, as JSON on standard output, every tool the Claude driver's MCP server lists with every binding on: what Claude
// is told, as the SDK turns each tool's zod shape into its JSON Schema. tools/schemacheck checks each schema against
// what every harness accepts (docs/ci-tiers.md "Tool schemas"). Nothing is called, started or reached: the server is
// listed over an in-memory transport, and every context it would read is a stand-in that is never asked.
//
//   node dist/test/dump-tools.js > claude-tools.json

import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { InMemoryTransport } from '@modelcontextprotocol/sdk/inMemory.js';

import { secretMcpServer } from '../src/driver.js';

const never = (): never => {
    throw new Error('dump-tools lists tools and calls none');
};

type Listed = { listing?: string; name: string; inputSchema: unknown }[];

// A bus sender's grant (bus-sender.ts busSendTool): never dialled here.
const kGrant = 'ada@127.0.0.1:6379';

/** Every tool, with the native bus send (and its legacy fallback) and with the legacy send alone. */
export async function listedTools(): Promise<Listed> {
    const answer = () => Promise.resolve({ receipt: '', error: 'dump-tools calls nothing' });
    const ask = () => Promise.resolve('refused: malformed');
    const native = secretMcpServer(ask, kGrant, answer, () => true, () => undefined, never, never, () => undefined,
        never, never, answer, never, never);
    const legacy = secretMcpServer(ask, kGrant);
    return [...(await listed(native)).map((t) => ({ listing: 'every-binding', ...t })),
        ...(await listed(legacy)).map((t) => ({ listing: 'legacy-bus', ...t }))];
}

async function listed(mcp: ReturnType<typeof secretMcpServer>): Promise<Listed> {
    const [clientSide, serverSide] = InMemoryTransport.createLinkedPair();
    const client = new Client({ name: 'dump-tools', version: '1' });
    await mcp.instance.connect(serverSide);
    await client.connect(clientSide);
    try {
        const { tools } = await client.listTools();
        return tools.map((t) => ({ name: t.name, inputSchema: t.inputSchema }));
    } finally {
        await client.close();
        await mcp.instance.close();
    }
}

const tools = await listedTools();
process.stdout.write(JSON.stringify({ tools: tools.map((t) => ({ source: 'claude', ...t })) }, null, 1) + '\n');
