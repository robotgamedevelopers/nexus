import { tool, type McpSdkServerConfigWithInstance } from '@anthropic-ai/claude-agent-sdk';
import { served } from './served.js';

export const kSessionOpenTool = 'nexus_session_open';
const kMaxNameBytes = 64;
const kMaxBriefBytes = 32000;

export interface SessionOpenFields {
    name: string;
    brief: string;
}

export interface SessionOpenBinding {
    offered: () => boolean;
    watch: (changed: () => void) => void;
    call: (fields: SessionOpenFields) => Promise<{ receipt: string; error: string }>;
}

class Refused extends Error {}

function isSafeSingleLineText(text: string): boolean {
    if (!text.isWellFormed()) return false;
    for (const ch of text) {
        const cp = ch.codePointAt(0);
        if (cp === undefined || cp < 0x20 || (cp >= 0x7f && cp <= 0x9f) || cp === 0x061c || cp === 0x200e || cp === 0x200f ||
            (cp >= 0x202a && cp <= 0x202e) || (cp >= 0x2066 && cp <= 0x2069) ||
            (cp >= 0x200b && cp <= 0x200d) || cp === 0x2060 || cp === 0xfeff || cp === 0x2028 || cp === 0x2029) {
            return false;
        }
    }
    return true;
}

export function sessionOpenFields(raw: unknown): SessionOpenFields | string {
    try {
        if (!raw || typeof raw !== 'object' || Array.isArray(raw)) {
            throw new Refused('nexus_session_open arguments must be an object.');
        }
        const args = raw as Record<string, unknown>;
        const known = new Set(['name', 'brief', 'toolSummary']);
        for (const key of Object.keys(args)) {
            if (!known.has(key)) throw new Refused(`Unknown field "${key}".`);
        }
        const rawName = args['name'];
        if (typeof rawName !== 'string' || !rawName.isWellFormed()) {
            throw new Refused('Supply a valid UTF-8 string session name.');
        }
        const name = rawName.trim().toLowerCase();
        if (name === '') throw new Refused('Session name cannot be empty.');
        if (Buffer.byteLength(name, 'utf8') > kMaxNameBytes) {
            throw new Refused(`Session name must be at most ${kMaxNameBytes} UTF-8 bytes.`);
        }
        if (!isSafeSingleLineText(name)) {
            throw new Refused('Session name cannot hold control, bidirectional, zero-width, or separator characters.');
        }
        const rawBrief = args['brief'];
        if (typeof rawBrief !== 'string' || !rawBrief.isWellFormed()) {
            throw new Refused('Supply a valid UTF-8 string brief.');
        }
        const brief = rawBrief.trim();
        if (brief === '' || brief.includes('\0')) {
            throw new Refused('Brief must be non-empty text without NUL bytes.');
        }
        if (Buffer.byteLength(brief, 'utf8') > kMaxBriefBytes) {
            throw new Refused(`Brief must be at most ${kMaxBriefBytes} UTF-8 bytes.`);
        }
        if ('toolSummary' in args && args['toolSummary'] !== undefined && typeof args['toolSummary'] !== 'string') {
            throw new Refused('toolSummary must be a string.');
        }
        return { name, brief };
    } catch (e) {
        if (e instanceof Refused) return e.message;
        throw e;
    }
}

export function sessionOpenTool(binding: SessionOpenBinding) {
    return tool(...served(kSessionOpenTool), async (raw) => {
        const fields = sessionOpenFields(raw);
        if (typeof fields === 'string') {
            return { isError: true, content: [{ type: 'text' as const, text: fields }] };
        }
        const { receipt, error } = await binding.call(fields);
        const failed = error !== '';
        return { isError: failed, content: [{ type: 'text' as const, text: failed ? error : receipt }] };
    });
}

interface Registered { enabled: boolean; enable(): void; disable(): void }

/** Offer nexus_session_open on `mcp` only while the server line lists "session-open" in features. */
export function offerSessionOpen(mcp: McpSdkServerConfigWithInstance, binding: SessionOpenBinding): void {
    const registered = (mcp.instance as unknown as { _registeredTools: Partial<Record<string, Registered>> })._registeredTools;
    const handle = registered[kSessionOpenTool];
    if (!handle) throw new Error(`The MCP server did not register ${kSessionOpenTool}`);
    const update = (): void => {
        const want = binding.offered();
        if (handle.enabled !== want) {
            if (want) handle.enable();
            else handle.disable();
        }
    };
    update();
    binding.watch(update);
}
