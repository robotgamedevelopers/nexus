// The size guard on every nexus_* tool's result (drivers/rpc/nexus_rpc/result_cap.py is its twin for the RPC drivers;
// both hold the same cap and the same notice, and each driver's unit tests pin them).
//
// Why 64 KiB: Claude Code writes an MCP result larger than its limit (MAX_MCP_OUTPUT_TOKENS, 25,000 tokens by default)
// to a file and gives the AI only the file's name, so the AI pays a second read for what it asked. 64 KiB of the text
// these tools return (English, JSON, tables; about 3 to 4 bytes a token) is about 16,000 to 22,000 tokens: under that
// limit with room for the notice. A result past it is a listing the verb can narrow, so the notice says how.

import type { SdkMcpToolDefinition } from '@anthropic-ai/claude-agent-sdk';

/** The most UTF-8 bytes of text any nexus_* tool returns, the notice included. */
export const kToolResultCap = 64 * 1024;

/** How to get the rest from a tool whose help shows narrowing arguments, by tool; others get kGeneralHint. */
export const kNarrowingHints: Readonly<Record<string, string>> = {
    nexus_sprint: 'Name one record: action show with args [<name>]; for the queue, action queue with args ["--state", <state>] '
        + 'or ["--json"] (nova-sprint help show, help queue).',
    nexus_registry: 'Read one record: args [<kind>, "show", <name>]; history takes --max <n> (nova-config help).',
    nexus_config: 'Read one record: action "<kind> show" with name; history takes limit and since.',
};
export const kGeneralHint = 'Ask for less: name one record, or use the verb\'s own filter or paging arguments (its help '
    + 'lists them).';

/** The notice that ends a truncated result. */
export function truncationNotice(tool: string, fullBytes: number): string {
    return `\n\n[Result truncated: the full result is ${fullBytes} bytes; only its start is shown, ${kToolResultCap / 1024} `
        + `KiB with this note. ${kNarrowingHints[tool] ?? kGeneralHint}]`;
}

/** The longest prefix of `text` that is at most `bytes` UTF-8 bytes, cut between characters, never inside one. */
export function utf8Prefix(text: string, bytes: number): string {
    const buf = Buffer.from(text, 'utf8');
    if (buf.length <= bytes) return text;
    let cut = Math.max(0, bytes);
    while (cut > 0 && ((buf[cut] ?? 0) & 0xc0) === 0x80) cut--;   // buf[cut] is a continuation: back to its lead byte
    return buf.subarray(0, cut).toString('utf8');
}

// What a tool handler answers (the MCP CallToolResult, as the SDK types it).
type ToolResult = Awaited<ReturnType<SdkMcpToolDefinition['handler']>>;
type Content = ToolResult['content'][number];

/** `result` with its text held to kToolResultCap in all: unchanged when it fits; otherwise the text up to the cap,
 * less the notice, and the notice saying it was cut, the full size and how to get the rest. Non-text parts are kept. */
export function capResult(tool: string, result: ToolResult): ToolResult {
    const full = result.content.reduce((n, c) => n + (c.type === 'text' ? Buffer.byteLength(c.text, 'utf8') : 0), 0);
    if (full <= kToolResultCap) return result;
    const notice = truncationNotice(tool, full);
    let room = kToolResultCap - Buffer.byteLength(notice, 'utf8');
    let noticed = false;
    const content: Content[] = [];
    for (const c of result.content) {
        if (c.type !== 'text') {
            content.push(c);
            continue;
        }
        if (noticed) continue;
        const size = Buffer.byteLength(c.text, 'utf8');
        if (size <= room) {
            content.push(c);
            room -= size;
            continue;
        }
        content.push({...c, text: utf8Prefix(c.text, room) + notice});
        noticed = true;
    }
    return {...result, content};
}

/** A tool definition whose handler's result goes through capResult. */
// eslint-disable-next-line @typescript-eslint/no-explicit-any -- the SDK's own tools list is SdkMcpToolDefinition<any>
export function capped<S extends SdkMcpToolDefinition<any>>(def: S): S {
    const handler = def.handler;
    return {...def, handler: async (args: Parameters<S['handler']>[0], extra: unknown) => capResult(def.name, await handler(args, extra))};
}
