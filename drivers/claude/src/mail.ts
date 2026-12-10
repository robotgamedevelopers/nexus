// Server-brokered minimal Mox email tool (nexus_mail, roadmap t-v1-mail-min).
//
// The AI passes only {action, folder, uid, to, subject, body, limit}. The calling AI's own Mox mailbox credential
// (MOX_* secret in seat nexus-server) is resolved solely on nexus-server from the authenticated session identity; any
// attempt to name another AI, account, mailbox, or MOX_* credential is explicitly refused.

import {tool, type McpSdkServerConfigWithInstance} from '@anthropic-ai/claude-agent-sdk';
import {served} from './served.js';

export const kMailTool = 'nexus_mail';
export const kMailActions = ['list', 'read', 'send', 'reply'] as const;
export const kForbiddenCredentialKeys = [
    'ai', 'account', 'credential', 'secret', 'mailbox', 'from', 'password', 'user', 'as',
] as const;
export const kMailCrossAiRefusal =
    'Refused: nexus_mail uses only this AI\'s own server-held Mox mailbox credential; ' +
    'naming another AI or credential is not allowed.';

const kFolderMax = 128;
const kSubjectMax = 250;
const kBodyMax = 64000;
const kRecipientsMax = 20;
const kRecipientMax = 254;
const kUidRe = /^[0-9]{1,20}$/u;
const kMoxCredRe = /(?<![A-Za-z0-9_])MOX_[A-Za-z0-9_]+/u;

export interface MailFields {
    action: (typeof kMailActions)[number];
    folder?: string;
    uid?: string;
    to?: string[];
    subject?: string;
    body?: string;
    limit?: number;
}

export interface MailBinding {
    server: () => boolean;
    watch: (changed: () => void) => void;
    call: (fields: MailFields) => Promise<{receipt: string; error: string}>;
}

class Refused extends Error {}

function hasControl(text: string): boolean {
    for (let i = 0; i < text.length; i++) {
        const code = text.charCodeAt(i);
        if (code < 0x20 || code === 0x7f) return true;
    }
    return false;
}

function hasMoxRef(text: string): boolean {
    return kMoxCredRe.test(text);
}

function validRecipient(addr: string): boolean {
    if (addr.length < 3 || addr.length > kRecipientMax || hasControl(addr)) return false;
    for (const bad of [' ', ',', ';', '<', '>', '"', '\\']) {
        if (addr.includes(bad)) return false;
    }
    const at = addr.indexOf('@');
    if (at <= 0 || at === addr.length - 1 || addr.includes('@', at + 1)) return false;
    const domain = addr.slice(at + 1);
    return domain.includes('.') && !domain.startsWith('.') && !domain.endsWith('.') && !domain.includes('..');
}

export function mailFields(args: Record<string, unknown>): MailFields | string {
    try {
        const known = new Set(['action', 'folder', 'uid', 'to', 'subject', 'body', 'limit']);
        const forbidden = new Set<string>(kForbiddenCredentialKeys);
        for (const key of Object.keys(args)) {
            if (forbidden.has(key)) throw new Refused(kMailCrossAiRefusal);
            if (!known.has(key)) throw new Refused(`Unknown field "${key}".`);
        }

        const rawAction = args['action'];
        if (typeof rawAction !== 'string' || !(kMailActions as readonly string[]).includes(rawAction)) {
            const shown = typeof rawAction === 'string' ? rawAction : '';
            throw new Refused(`Unknown action "${shown}": use list, read, send, or reply.`);
        }
        const action = rawAction as MailFields['action'];

        let folder: string | undefined;
        if ('folder' in args && args['folder'] !== undefined) {
            const raw = args['folder'];
            if (typeof raw !== 'string' || raw.length === 0 || Buffer.byteLength(raw, 'utf8') > kFolderMax || hasControl(raw)) {
                throw new Refused('folder must be 1 to 128 printable characters without line breaks.');
            }
            if (hasMoxRef(raw)) throw new Refused(kMailCrossAiRefusal);
            folder = raw;
        }

        let uid: string | undefined;
        if ('uid' in args && args['uid'] !== undefined) {
            const raw = args['uid'];
            if (typeof raw !== 'string' || !kUidRe.test(raw)) {
                throw new Refused('uid must be 1 to 20 digits.');
            }
            if (hasMoxRef(raw)) throw new Refused(kMailCrossAiRefusal);
            uid = raw;
        }

        let to: string[] | undefined;
        if ('to' in args && args['to'] !== undefined) {
            const raw = args['to'];
            if (!Array.isArray(raw) || raw.length > kRecipientsMax) {
                throw new Refused('to must be a list of 1 to 20 recipient email addresses.');
            }
            const addrs: string[] = [];
            for (const item of raw) {
                if (typeof item !== 'string') {
                    throw new Refused('each recipient in to must be a valid email address without header breaks.');
                }
                if (hasMoxRef(item)) throw new Refused(kMailCrossAiRefusal);
                if (!validRecipient(item)) {
                    throw new Refused('each recipient in to must be a valid email address without header breaks.');
                }
                addrs.push(item);
            }
            to = addrs;
        }

        let subject: string | undefined;
        if ('subject' in args && args['subject'] !== undefined) {
            const raw = args['subject'];
            if (typeof raw !== 'string') throw new Refused('subject must be text.');
            if (hasMoxRef(raw)) throw new Refused(kMailCrossAiRefusal);
            if (raw.length === 0 || Buffer.byteLength(raw, 'utf8') > kSubjectMax || hasControl(raw)) {
                throw new Refused('subject must be 1 to 250 characters without line breaks or control characters.');
            }
            subject = raw;
        }

        let body: string | undefined;
        if ('body' in args && args['body'] !== undefined) {
            const raw = args['body'];
            if (typeof raw !== 'string' || raw.length === 0 || Buffer.byteLength(raw, 'utf8') > kBodyMax || raw.includes('\0')) {
                throw new Refused('body must be 1 to 64000 bytes without NUL bytes.');
            }
            body = raw;
        }

        let limit: number | undefined;
        if ('limit' in args && args['limit'] !== undefined) {
            const raw = args['limit'];
            if (typeof raw !== 'number' || !Number.isInteger(raw) || raw < 1 || raw > 50) {
                throw new Refused('limit must be an integer from 1 to 50.');
            }
            limit = raw;
        }

        if (action === 'list') {
            if (uid !== undefined || to !== undefined || subject !== undefined || body !== undefined) {
                throw new Refused('list takes only action, optional folder, and optional limit (1..50).');
            }
            return {
                action: 'list',
                ...(folder !== undefined ? {folder} : {}),
                ...(limit !== undefined ? {limit} : {}),
            };
        }
        if (action === 'read') {
            if (to !== undefined || subject !== undefined || body !== undefined || limit !== undefined) {
                throw new Refused('read takes only action, uid, and optional folder.');
            }
            if (uid === undefined) throw new Refused('read requires uid (1 to 20 digits).');
            return {
                action: 'read',
                uid,
                ...(folder !== undefined ? {folder} : {}),
            };
        }
        if (action === 'send') {
            if (folder !== undefined || uid !== undefined || limit !== undefined) {
                throw new Refused('send takes only action, to, subject, and body.');
            }
            if (to === undefined || to.length === 0) throw new Refused('send requires 1 to 20 recipient email addresses in to.');
            if (subject === undefined) throw new Refused('send requires subject (1 to 250 characters, no line breaks or control characters).');
            if (body === undefined) throw new Refused('send requires non-empty body (at most 64000 bytes, no NUL bytes).');
            return {action: 'send', to, subject, body};
        }

        // reply
        if (limit !== undefined) throw new Refused('reply does not take limit.');
        if (uid === undefined) throw new Refused('reply requires uid (1 to 20 digits).');
        if (to?.length === 0) {
            throw new Refused('to, when given on reply, must contain 1 to 20 recipient email addresses.');
        }
        if (body === undefined) throw new Refused('reply requires non-empty body (at most 64000 bytes, no NUL bytes).');
        return {
            action: 'reply',
            uid,
            body,
            ...(folder !== undefined ? {folder} : {}),
            ...(to !== undefined ? {to} : {}),
            ...(subject !== undefined ? {subject} : {}),
        };
    } catch (e) {
        if (e instanceof Refused) return e.message;
        throw e;
    }
}

const answer = (text: string, isError: boolean) => ({content: [{type: 'text' as const, text}], isError});

export function mailTool(binding: MailBinding) {
    return tool(...served(kMailTool), async (args: Record<string, unknown>) => {
        const fields = mailFields(args);
        if (typeof fields === 'string') return answer(fields, true);
        const {receipt, error} = await binding.call(fields);
        return answer(error !== '' ? error : receipt, error !== '');
    });
}

interface Registered { enabled: boolean; enable(): void; disable(): void }

export function offerMail(mcp: McpSdkServerConfigWithInstance, binding: MailBinding): void {
    const registered = (mcp.instance as unknown as {_registeredTools: Partial<Record<string, Registered>>})._registeredTools;
    const handle = registered[kMailTool];
    if (!handle) throw new Error(`The MCP server did not register ${kMailTool}`);
    const update = (): void => {
        const want = binding.server();
        if (handle.enabled !== want) {
            if (want) handle.enable();
            else handle.disable();
        }
    };
    update();
    binding.watch(update);
}
