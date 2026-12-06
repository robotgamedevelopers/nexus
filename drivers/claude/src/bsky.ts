// Minimal server-brokered Bluesky tool (nexus_bsky, roadmap t-v1-bsky-min).
//
// The AI passes only action and action-specific parameters; never a credential, account, or AI selector.
// Every call is validated here first and relayed to nexus-server as one `bsky` line answered by a `bus-result`.

import { tool, type McpSdkServerConfigWithInstance } from '@anthropic-ai/claude-agent-sdk';
import { served } from './served.js';

export const kBskyTool = 'nexus_bsky';
export const kBskyCrossAiRefusal =
    'Refused: nexus_bsky uses only this AI\'s own server-held Bluesky credential; naming another AI or credential is not allowed.';

const kActions = ['timeline', 'notifications', 'post', 'reply', 'follow'] as const;
const kForbiddenKeys = new Set(['ai', 'account', 'credential', 'secret', 'handle', 'password', 'as', 'from']);
const kKnownKeys = new Set(['action', 'text', 'uri', 'cid', 'actor', 'limit']);
const kMaxTextBytes = 3000;
const kMaxTextGraphemes = 300;
const kBskyRef = /(?:^|[^A-Za-z0-9_])BSKY_[A-Za-z0-9_]+/u;
const kUri = /^at:\/\/[^\s]+$/u;
const kCid = /^[A-Za-z0-9._:-]+$/u;
const kHandle = /^[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)+$/u;
const kDid = /^did:[a-z0-9]+:[A-Za-z0-9._:%-]+$/u;

export interface BskyFields {
    action: 'timeline' | 'notifications' | 'post' | 'reply' | 'follow';
    text?: string;
    uri?: string;
    cid?: string;
    actor?: string;
    limit?: number;
}

export interface BskyBinding {
    offered(): boolean;
    watch(changed: () => void): void;
    call(fields: BskyFields): Promise<{ receipt: string; error: string }>;
}

interface Answer {
    [key: string]: unknown;
    isError: boolean;
    content: { type: 'text'; text: string }[];
}

function answer(text: string, failed = false): Answer {
    return { isError: failed, content: [{ type: 'text', text }] };
}

class Refused extends Error {}

export function graphemeCount(text: string): number {
    let count = 0;
    let afterZwj = false;
    for (const ch of text) {
        const cp = ch.codePointAt(0) ?? 0;
        if (cp === 0x200d) {
            afterZwj = true;
            continue;
        }
        if ((cp >= 0x0300 && cp <= 0x036f) ||
            (cp >= 0x1ab0 && cp <= 0x1aff) ||
            (cp >= 0x1dc0 && cp <= 0x1dff) ||
            (cp >= 0x20d0 && cp <= 0x20ff) ||
            (cp >= 0xfe00 && cp <= 0xfe0f) ||
            (cp >= 0xfe20 && cp <= 0xfe2f) ||
            (cp >= 0xe0100 && cp <= 0xe01ef) ||
            (cp >= 0x1f3fb && cp <= 0x1f3ff)) {
            continue;
        }
        if (afterZwj) {
            afterZwj = false;
            continue;
        }
        count++;
    }
    return count;
}

function checkText(args: Record<string, unknown>): string {
    const value = args['text'];
    if (typeof value !== 'string' || value === '') throw new Refused('text is required and must be a non-empty string.');
    if (value.includes('\0')) throw new Refused('text cannot contain NUL bytes.');
    if (Buffer.byteLength(value, 'utf8') > kMaxTextBytes) throw new Refused('text exceeds 3000 bytes.');
    if (graphemeCount(value) > kMaxTextGraphemes) throw new Refused('text exceeds 300 graphemes.');
    return value;
}

function shown(action: unknown): string {
    return typeof action === 'string' ? action : action === undefined ? '' : JSON.stringify(action);
}

/** Validate nexus_bsky arguments into a `bsky` message payload, or return the refusal string. */
export function bskyFields(args: Record<string, unknown>): BskyFields | string {
    try {
        for (const key of Object.keys(args)) {
            if (kForbiddenKeys.has(key)) throw new Refused(kBskyCrossAiRefusal);
            if (!kKnownKeys.has(key)) throw new Refused(`Unknown field "${key}".`);
        }
        for (const key of ['uri', 'cid', 'actor'] as const) {
            const val = args[key];
            if (typeof val === 'string' && kBskyRef.test(val)) throw new Refused(kBskyCrossAiRefusal);
        }
        const action = args['action'];
        if (typeof action !== 'string' || !(kActions as readonly string[]).includes(action)) {
            throw new Refused(`Unknown action "${shown(action)}": use timeline, notifications, post, reply, or follow.`);
        }
        if (action === 'timeline' || action === 'notifications') {
            for (const extra of ['text', 'uri', 'cid', 'actor']) {
                if (extra in args && args[extra] !== undefined) {
                    throw new Refused(`${action} takes only action and optional limit (1..50).`);
                }
            }
            const out: BskyFields = { action };
            if ('limit' in args && args['limit'] !== undefined) {
                const limit = args['limit'];
                if (typeof limit !== 'number' || !Number.isInteger(limit) || limit < 1 || limit > 50) {
                    throw new Refused('limit must be an integer from 1 to 50.');
                }
                out.limit = limit;
            }
            return out;
        }
        if (action === 'post') {
            for (const extra of ['uri', 'cid', 'actor', 'limit']) {
                if (extra in args && args[extra] !== undefined) {
                    throw new Refused('post takes only action and text.');
                }
            }
            return { action: 'post', text: checkText(args) };
        }
        if (action === 'reply') {
            for (const extra of ['actor', 'limit']) {
                if (extra in args && args[extra] !== undefined) {
                    throw new Refused('reply takes only action, text, uri, and optional cid.');
                }
            }
            const text = checkText(args);
            const uri = args['uri'];
            if (typeof uri !== 'string' || uri.length > 512 || !kUri.test(uri)) {
                throw new Refused('reply requires uri starting with at://.');
            }
            const out: BskyFields = { action: 'reply', text, uri };
            if ('cid' in args && args['cid'] !== undefined) {
                const cid = args['cid'];
                if (typeof cid !== 'string' || cid === '' || cid.length > 256 || !kCid.test(cid)) {
                    throw new Refused('cid must be a valid CID string.');
                }
                out.cid = cid;
            }
            return out;
        }
        for (const extra of ['text', 'uri', 'cid', 'limit']) {
            if (extra in args && args[extra] !== undefined) {
                throw new Refused('follow takes only action and actor.');
            }
        }
        const actor = args['actor'];
        if (typeof actor !== 'string') throw new Refused('follow requires actor (a Bluesky handle or did:...).');
        const clean = actor.startsWith('@') ? actor.slice(1) : actor;
        if (clean.length < 3 || clean.length > 253 || (!kHandle.test(clean) && !kDid.test(clean))) {
            throw new Refused('follow requires actor (a Bluesky handle or did:...).');
        }
        return { action: 'follow', actor };
    } catch (e) {
        if (e instanceof Refused) return e.message;
        throw e;
    }
}

export function bskyTool(binding: BskyBinding) {
    return tool(...served(kBskyTool), async (raw) => {
        const fields = bskyFields(raw);
        if (typeof fields === 'string') return answer(fields, true);
        const { receipt, error } = await binding.call(fields);
        return answer(error !== '' ? error : receipt, error !== '');
    });
}

interface Registered { enabled: boolean; enable(): void; disable(): void }

/** Offer nexus_bsky on `mcp` only while the server line lists "bsky" in features. */
export function offerBsky(mcp: McpSdkServerConfigWithInstance, binding: BskyBinding): void {
    const registered = (mcp.instance as unknown as { _registeredTools: Partial<Record<string, Registered>> })._registeredTools;
    const handle = registered[kBskyTool];
    if (!handle) throw new Error(`The MCP server did not register ${kBskyTool}`);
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
