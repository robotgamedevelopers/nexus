// The registry fixes the endpoint and sending identity. Only the host process can reach Redis.
import {spawn} from 'node:child_process';
import {homedir} from 'node:os';
import {join} from 'node:path';
import {tool} from '@anthropic-ai/claude-agent-sdk';
import type {BusQueryArgs} from './protocol.js';
import {served} from './served.js';

const name = /^[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$/u;
export const sendName = 'nexus_bus_send';

export interface PeerMessage { to: string; subject: string; body: string; reply_to?: string | undefined; at?: string | undefined; in?: string | undefined; key?: string | undefined; every?: string | undefined }
export type NativeSend = (args: PeerMessage) => Promise<{receipt: string; error: string}>;

export type BusStatus = (query: BusQueryArgs) => Promise<{receipt: string; error: string}>;
const nativeId = /^nx-[1-9]\d*-[a-f0-9]{32}$/u;
const notesId = /^n[wb]-(?:[0-9a-f]{16}-)?[1-9]\d{0,18}$/u;
const whoName = /^[a-zA-Z0-9][a-zA-Z0-9._-]{0,127}$/u;
const notesActions = ['scheduled','cancel','board','board all','board post','board read','board save','board take'] as const;
// tools.json's nexus_bus_status text maxLength.
const statusTextLimit = 65536;
interface StatusArgs extends BusQueryArgs { after?: string | undefined; taking?: string | undefined; on?: string | undefined; off?: string | undefined }
// What a notes verb takes beyond itself (docs/notes.md): an id, and for a post its text, recipient and files.
function notesArgs(a: StatusArgs): string {
    const given = (k: keyof StatusArgs) => a[k] !== undefined;
    if (given('taking') || given('on') || given('off')) return `${a.action} takes no taking, on or off.`;
    const needsId = ['cancel', 'board read', 'board save', 'board take'].includes(a.action);
    if (needsId !== given('id')) return needsId ? `Give the id with ${a.action}.` : `${a.action} takes no id.`;
    if (needsId && !notesId.test(a.id ?? '')) return 'Give an id as scheduled or board lists it (nw-… or nb-…).';
    if ((a.action === 'board post') !== given('text')) return a.action === 'board post' ? 'Give the note\'s text.' : `${a.action} takes no text.`;
    if (a.action !== 'board post' && (given('to') || given('attach'))) return 'Only board post takes to and attach.';
    if (a.action !== 'board save' && given('name')) return 'Only board save takes name.';
    return '';
}
// The other actions, asked as one line ("who ada", "status text …", "notify off turn-ended"), as before the notes.
function statusLine(a: StatusArgs): {line: string; problem: string} {
    const {action, id, name, text, taking, on, off} = a;
    const refuse = (problem: string) => ({line: '', problem});
    if (action === 'show sessions') {
        if (Object.keys(a).some(k => !['action','name','after'].includes(k)) ||
            (name !== undefined && !whoName.test(name)) || !/^[0-9]{1,20}$/u.test(a.after ?? '0'))
            return refuse('List tabs with an optional AI name and last session ID.');
        return {line: `show sessions ${name ?? '*'} ${a.after ?? '0'}`, problem: ''};
    }
    if (a.after !== undefined) return refuse('Only show sessions takes after.');
    if (action === 'name') {
        // The session's own name, as the session menu shows it (docs/merge.md): nexus keeps it lowercase.
        if (Object.keys(a).some(k => !['action', 'text'].includes(k)) || text === undefined || text.trim() === '' ||
            text.length > 1024)
            return refuse('Give the name action the session\'s name as text (some words), and nothing else.');
        return {line: `name ${text}`, problem: ''};
    }
    if (a.to !== undefined || a.attach !== undefined) return refuse('Only board post takes to and attach.');
    if ((on !== undefined || off !== undefined) && (action !== 'notify' || (on !== undefined && off !== undefined)))
        return refuse('Give the notify action one of on or off, or neither to see your settings.');
    if ((action === 'status') !== (text !== undefined || taking !== undefined))
        return refuse('Give the status action text (what you work on: any words, punctuation included; friends ' +
            'read its first 200 bytes as one line), taking (open, busy or clear), or both, and nothing else.');
    // Any words, as tools.json allows (its maxLength); the server keeps the first 200 bytes as one line and its answer
    // says when it cut (Hub::busStatus; Johnny, 2026-12-05).
    if (text !== undefined && (text.trim() === '' || text.length > statusTextLimit))
        return refuse(`A status text is some words, at most ${statusTextLimit} characters.`);
    if ((action === 'delivery') !== (id !== undefined) || (id !== undefined && !nativeId.test(id)))
        return refuse('Give an id with the delivery action, and only with it.');
    if (action === 'start' && name === undefined) return refuse('Give the start action the name of the AI to start.');
    if (action === 'restart' && name === undefined)
        return refuse('Give the restart action the name of the AI to restart.');
    if (name !== undefined && ((action !== 'who' && action !== 'start' && action !== 'restart') || !whoName.test(name)))
        return refuse('Give a name with the who, start or restart action, and only with it.');
    return {problem: '', line: id !== undefined ? `delivery ${id}` : name !== undefined ? `${action} ${name}`
        // Both in one call (rough edge 14): the server takes `status <taking> text <words>`.
        : text !== undefined ? `status ${taking !== undefined ? `${taking} ` : ''}text ${text}`
        : taking !== undefined ? `status ${taking}`
        : on !== undefined ? `notify on ${on}` : off !== undefined ? `notify off ${off}` : action};
}
export function nativeBusStatus(query: BusStatus) {
    return tool(...served('nexus_bus_status'), async raw => {
        const args = raw as unknown as StatusArgs;
        let q: BusQueryArgs;
        if ((notesActions as readonly string[]).includes(args.action)) {
            const problem = notesArgs(args);
            if (problem) return {isError: true, content: [{type:'text' as const, text: problem}]};
            q = args;
        } else {
            const {line, problem} = statusLine(args);
            if (problem) return {isError: true, content: [{type:'text' as const, text: problem}]};
            q = {action: line};
        }
        const {receipt,error} = await query(q);
        return {isError: Boolean(error), content: [{type:'text' as const, text:error || receipt}]};
    });
}

/** The AI's nexus_own and nexus_duty (docs/coming-back.md): one `ledger` line to the server, answered by bus-result. */
export interface LedgerArgs {
    action: 'declare' | 'release' | 'list' | 'duty';
    id?: string | undefined; what?: string | undefined; until?: string | undefined; how_to_stop?: string | undefined;
    state?: string | undefined; note?: string | undefined;
}
export type LedgerAsk = (args: LedgerArgs) => Promise<{receipt: string; error: string}>;

const answer = ({receipt, error}: {receipt: string; error: string}) =>
    ({isError: Boolean(error), content: [{type: 'text' as const, text: error || receipt}]});

export function ledgerTools(ask: LedgerAsk) {
    const own = tool(...served('nexus_own'), async raw => {
        const {action, id, what, until: by, how_to_stop} = raw as unknown as LedgerArgs;
        if ((action === 'declare') !== (what !== undefined))
            return answer({receipt: '', error: 'Give what with declare, and only with it.'});
        if ((action === 'release') !== (id !== undefined))
            return answer({receipt: '', error: 'Give id with release, and only with it.'});
        return answer(await ask({action, id, what, until: by, how_to_stop}));
    });
    const duty = tool(...served('nexus_duty'), async raw => {
        const {state, until: by, note} = raw as unknown as Omit<LedgerArgs, 'action'>;
        if (state === undefined && (by !== undefined || note !== undefined))
            return answer({receipt: '', error: 'Give until and note with a state.'});
        return answer(await ask({action: 'duty', state, until: by, note}));
    });
    return [own, duty] as const;
}

const busId = /^\d+-\d+$/u;
// A subject is one line (src/sync/bus_envelope.h; the server refuses any other): tools.json's pattern refuses the
// control characters (C0, DEL, C1), and these the line and paragraph separators, which no pattern can name for every
// harness (Go's regexp has no \u escape, and the SDK writes them back as \u2028 and \u2029).
const separator = /[\r\n\u2028\u2029]/u;
const notOneLine = {isError: true, content: [{type: 'text' as const, text: 'A subject is one line, with no control characters.'}]};

export function nativeBusTool(send: NativeSend, legacy?: ReturnType<typeof busSendTool>, supportsNative?: () => boolean) {
    return tool(...served('nexus_bus_send'),
        async (raw, extra) => {
            // As tools.json's nexus_bus_send allows: an AI of this nexus by its name or as nexus/<name>, or an AI
            // outside nexus in the sending AI's bus roster; the server decides which, and refuses any other.
            const args = raw as unknown as PeerMessage;
            if (separator.test(args.subject)) return notOneLine;
            if (Object.hasOwn(args, 'key') && typeof args.key !== 'string')
                return {isError: true, content: [{type: 'text' as const, text: 'A key must be a string. Omit it for an unkeyed message.'}]};
            const timed = args.at !== undefined || args.in !== undefined || args.every !== undefined;
            if (args.key !== undefined && !timed)
                return {isError: true, content: [{type: 'text' as const, text: 'A key names a timed message; give at, in or every with it.'}]};
            // A timer (docs/notes.md, "Timers"): its key makes setting it again a replacement, never a second timer.
            if (args.every !== undefined && args.key === undefined)
                return {isError: true, content: [{type: 'text' as const, text: 'A timer needs a key (a slug, such as daily-review), so that setting it again replaces it rather than stacking a second one.'}]};
            if (timed && args.at !== undefined && args.in !== undefined)
                return {isError: true, content: [{type: 'text' as const, text: 'Give at or in, not both.'}]};
            if (timed && legacy && supportsNative && !supportsNative())
                return {isError: true, content: [{type: 'text' as const, text: 'A timed message needs a nexus server with native messaging.'}]};
            if (legacy && supportsNative && !supportsNative())
                return legacy.handler(raw, extra);
            // A reply to a nova-bus message ("1796003830024-0") goes back over the nova-bus with --re when this AI
            // has a sender grant; without one it is delivered natively with the id kept in the text.
            let message: PeerMessage = args;
            if (args.reply_to && busId.test(args.reply_to)) {
                if (legacy) return legacy.handler(raw, extra);
                const {reply_to, ...rest} = args;
                message = {...rest, body: `In reply to message bus id ${reply_to}\n\n${rest.body}`};
            }
            const {receipt, error} = await send(message);
            return {isError: Boolean(error), content: [{type: 'text' as const, text: error || receipt}]};
        });
}

export function busErrorWords(stderr: string): string {
    for (const raw of stderr.split(/\r?\n/)) {
        if (!raw.startsWith('nova-bus') && !raw.startsWith('nova-secrets') && !raw.startsWith('SEND FAILED')) continue;
        let clean = '';
        for (const ch of raw) {
            const code = ch.charCodeAt(0);
            clean += (code < 0x20 || code === 0x7f) ? ' ' : ch;
        }
        clean = clean.slice(0, 200).trim();
        if (clean) return clean;
    }
    return '';
}

export function busSendFailureText(code: number | null, signal: NodeJS.Signals | null, stderr: string): string {
    const words = busErrorWords(stderr);
    const detail = words || (signal ? `nova-bus send stopped by ${signal}` : `nova-bus send exited ${code ?? 'unknown'} (transient failure)`);
    return `Bus send failed: ${detail}. Send it again shortly.`;
}

export function busSendTool(grant: string) {
    const parts = grant.split('@');
    const [ai, endpoint] = parts;
    if (parts.length !== 2 || !ai || !name.test(ai) || !endpoint ||
        !/^127\.0\.0\.1:[1-9]\d{0,4}$/u.test(endpoint) || Number(endpoint.split(':')[1]) > 65535)
        throw new Error('Invalid message bus send grant.');
    return tool(...served('nexus_bus_send.peer'),
        async raw => {
            const {to, subject, body, reply_to} = raw as unknown as PeerMessage;
            if (separator.test(subject)) return notOneLine;
            const home = homedir();
            const result = await new Promise<string>((resolve, reject) => {
                const child = spawn(join(home, '.local/bin/nova-secrets'), ['exec', '--only', 'NOVA_BUS_PASSWORD', '--',
                    join(home, '.local/bin/nova-bus'), 'send', '--as', ai, '--to', to,
                    ...(reply_to ? ['--re', reply_to] : []), '--', subject, '-'], {
                    cwd: home, env: {HOME: home, PATH: '/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin',
                        NOVA_BUS_USER: 'bus', NOVA_BUS_REDIS: endpoint}, timeout: 15000,
                    stdio: ['pipe', 'pipe', 'pipe']});
                let output = '';
                let stderr = '';
                child.stdout.on('data', (chunk: Buffer) => { output = (output + chunk.toString()).slice(-4096); });
                child.stderr.on('data', (chunk: Buffer) => { stderr = (stderr + chunk.toString()).slice(-4096); });
                child.once('error', err => { reject(new Error(`Bus send could not start (${err.message}). Send it again shortly.`)); });
                child.once('close', (code, signal) => {
                    if (code === 0) resolve(output.trim());
                    else reject(new Error(busSendFailureText(code, signal, stderr)));
                });
                child.stdin.on('error', () => { /* close supplies the authoritative command result */ });
                child.stdin.end(body + '\n');
            });
            return {content: [{type: 'text' as const, text: result}]};
        });
}
