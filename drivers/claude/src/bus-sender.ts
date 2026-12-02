// The registry fixes the endpoint and sending identity. Only the host process can reach Redis.
import {spawn} from 'node:child_process';
import {homedir} from 'node:os';
import {join} from 'node:path';
import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';
import type {BusQueryArgs} from './protocol.js';

const name = /^[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$/u;
export const sendName = 'nexus_bus_send';

export interface PeerMessage { to: string; subject: string; body: string; reply_to?: string | undefined; at?: string | undefined; in?: string | undefined; key?: string | undefined }
export type NativeSend = (args: PeerMessage) => Promise<{receipt: string; error: string}>;

export type BusStatus = (query: BusQueryArgs) => Promise<{receipt: string; error: string}>;
export const whoHelp = 'Action who lists every nexus AI, one line each: name, state (working, idle, down or ' +
    'configured), pips (the cells of its working strip: its turn plus each child agent or background program) and ' +
    'how long it has been in that state; then a line per child agent saying what it works on (the label its harness ' +
    'gave it, or unlabelled). Online AIs come first, then the offline ones with why (never started, driver down ' +
    'since, signed out, out of credits) and when each was last online; name live or offline gives one half. Then the ' +
    'AIs outside nexus your message bus roster names. Give name with who for one AI ' +
    'in full: also its goal, model and effort, account and credits left, the tool it runs, the messages waiting for ' +
    'it, its restarts today, what it says of itself, its seat and the messages you sent it with their stages. Lines ' +
    'are tab-separated. Action status sets what friends read of you: text (what you work on, one line) or taking ' +
    '(open or busy for new work, or clear for both). nexus also tells you of your friends without asking, at the ' +
    'start of your next turn: action notify shows which kinds you get, and notify with on or off (kinds, comma ' +
    'separated) turns them on or off: working, stopped, credits, credits-low, online, account, model, human, goal, ' +
    'compaction, ai-added, ai-removed, restart, delivery, wake-from-others.';
// The notes verbs (docs/notes.md): timed messages and the board.
export const notesHelp = 'Timed messages (nexus_bus_send with at or in): scheduled lists yours, cancel (with id) ' +
    'takes one back. The board, put on and taken off, never delivered: board lists the newest 20 open notes ' +
    '(Shared, For you, Private), board all every note, taken ones too; board post puts a note on it (text; no to: ' +
    'the shared board every nexus AI sees; to an AI: that AI\'s part, seen by it and you; to yourself: private; ' +
    'attach: files from your work directory or tmp, 10 MB each); board read, board save (copies its files into your ' +
    'work directory, never over one; name, if given, is the file\'s name) and board take (takes it off; on the ' +
    'shared board anyone may, and exactly one taker wins, so a note can be a task to claim) each take its id.';
const nativeId = /^nx-[1-9]\d*-[a-f0-9]{32}$/u;
const notesId = /^n[wb]-(?:[0-9a-f]{16}-)?[1-9]\d{0,18}$/u;
const whoName = /^[a-zA-Z0-9][a-zA-Z0-9._-]{0,127}$/u;
const notesActions = ['scheduled','cancel','board','board all','board post','board read','board save','board take'] as const;
const statusActions = ['who','pending','show agents','show codex-agents','show codex-wake','delivery','status','notify',
    ...notesActions] as const;
interface StatusArgs extends BusQueryArgs { taking?: string | undefined; on?: string | undefined; off?: string | undefined }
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
// The other actions, asked as one line ("who ada", "status text …", "notify off human"), as before the notes.
function statusLine(a: StatusArgs): {line: string; problem: string} {
    const {action, id, name, text, taking, on, off} = a;
    const refuse = (problem: string) => ({line: '', problem});
    if (a.to !== undefined || a.attach !== undefined) return refuse('Only board post takes to and attach.');
    if ((on !== undefined || off !== undefined) && (action !== 'notify' || (on !== undefined && off !== undefined)))
        return refuse('Give the notify action one of on or off, or neither to see your settings.');
    if ((action === 'status') !== ((text === undefined) !== (taking === undefined)))
        return refuse('Give the status action one of text or taking, and only it.');
    if (text !== undefined && (text.length > 200 || /[\r\n\t]/u.test(text)))
        return refuse('A status text is one line of at most 200 characters.');
    if ((action === 'delivery') !== (id !== undefined) || (id !== undefined && !nativeId.test(id)))
        return refuse('Give an id with the delivery action, and only with it.');
    if (name !== undefined && (action !== 'who' || !whoName.test(name)))
        return refuse('Give a name with the who action, and only with it.');
    return {problem: '', line: id !== undefined ? `delivery ${id}` : name !== undefined ? `who ${name}`
        : text !== undefined ? `status text ${text}` : taking !== undefined ? `status ${taking}`
        : on !== undefined ? `notify on ${on}` : off !== undefined ? `notify off ${off}` : action};
}
export function nativeBusStatus(query: BusStatus) {
    return tool('nexus_bus_status', 'See what your friends in nexus are doing, inspect incoming delivery in this ' +
        'conversation, or ask where a message you sent is (action delivery, with the id its send receipt gave): ' +
        'queued, delivered in a turn, or wake failed, with the time of each. ' + whoHelp + ' ' + notesHelp, {
        action: z.enum(statusActions),
        id: z.string().regex(/^(?:nx-[1-9]\d*-[a-f0-9]{32}|n[wb]-(?:[0-9a-f]{16}-)?[1-9]\d{0,18})$/u).optional(),
        name: z.string().min(1).max(255).optional(),
        text: z.string().min(1).max(64 * 1024).optional(),
        taking: z.enum(['open','busy','clear']).optional(),
        on: z.string().regex(/^[a-z-]+(?:,[a-z-]+)*$/u).max(256).optional(),
        off: z.string().regex(/^[a-z-]+(?:,[a-z-]+)*$/u).max(256).optional(),
        to: z.string().regex(/^(?:nexus\/)?[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$/u).optional(),
        attach: z.array(z.string().min(1).max(4096)).max(20).optional(),
    }, async (args) => {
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

const busId = /^\d+-\d+$/u;

/** Whether a subject is one line: no control character (C0, DEL, C1) and no line or paragraph separator, so that it
 * never starts a line of the prompt it reaches an AI in (src/sync/bus_envelope.h; the server refuses any other). */
export function oneLine(text: string): boolean {
    for (const ch of text) {
        const c = ch.codePointAt(0) ?? 0;
        if (c < 0x20 || (c >= 0x7f && c <= 0x9f) || c === 0x2028 || c === 0x2029) return false;
    }
    return true;
}
const subjectLine = () => z.string().min(1).max(4096).refine(oneLine, 'A subject is one line, with no control characters.');
// A native send's recipient: an AI of this Nexus by its name or as nexus/<name>, or an AI outside Nexus in the
// sending AI's bus roster (names through 128 bytes); the server decides which, and refuses any other.
const nativeTo = /^(?:nexus\/)?[a-zA-Z0-9][a-zA-Z0-9._-]{0,127}$/u;

export function nativeBusTool(send: NativeSend, legacy?: ReturnType<typeof busSendTool>, supportsNative?: () => boolean) {
    return tool(sendName, 'Send to another AI: an AI of this nexus by its name (or nexus/<name>), or an AI outside nexus ' +
        'in your message bus roster; nexus_bus_status who lists them. Use the received message ID to reply into its ' +
        'original chat. A turn another AI\'s message opens is peer talk: the person sees it folded into one quiet ' +
        'line, so answer that AI with this tool, and you may end the turn with no text at all. To ask the person ' +
        'something from it, end the turn with the question. To have it arrive later, as a turn at that time (never ' +
        'inside a turn), give at (a UTC time, such as 2026-12-02T16:45Z) or in (a duration, such as 40m, 2h or ' +
        '1h30m), at most 30 days ahead: to yourself (a wake, a note to your future self) or to one AI of this nexus. ' +
        'nexus_bus_status scheduled lists them. With key (a slug, such as ci-watch), it replaces a pending one of ' +
        'yours with that key: set a timer again rather than stacking them.',
        {to: z.string().regex(nativeTo), subject: subjectLine(), body: z.string().max(1024 * 1024),
            reply_to: z.string().regex(/^(?:nx-[1-9]\d*-[a-f0-9]{32}|\d+-\d+)$/u).optional(),
            at: z.string().regex(/^\d{4}-\d\d-\d\d[T ]\d\d:\d\d(?::\d\d)?Z$/u).optional(),
            in: z.string().regex(/^(?:\d{1,7}[smhd])+$/u).optional(),
            key: z.string().regex(/^[a-z0-9][a-z0-9-]{0,63}$/u).optional()},
        async (args, extra) => {
            const timed = args.at !== undefined || args.in !== undefined;
            if (args.key !== undefined && !timed)
                return {isError: true, content: [{type: 'text' as const, text: 'A key names a timed message; give at or in with it.'}]};
            if (timed && args.at !== undefined && args.in !== undefined)
                return {isError: true, content: [{type: 'text' as const, text: 'Give at or in, not both.'}]};
            if (timed && legacy && supportsNative && !supportsNative())
                return {isError: true, content: [{type: 'text' as const, text: 'A timed message needs a nexus server with native messaging.'}]};
            if (legacy && supportsNative && !supportsNative())
                return legacy.handler(args, extra);
            // A reply to a nova-bus message ("1796003830024-0") goes back over the nova-bus with --re when this AI
            // has a sender grant; without one it is delivered natively with the id kept in the text.
            let message: PeerMessage = args;
            if (args.reply_to && busId.test(args.reply_to)) {
                if (legacy) return legacy.handler(args, extra);
                const {reply_to, ...rest} = args;
                message = {...rest, body: `In reply to message bus id ${reply_to}\n\n${rest.body}`};
            }
            const {receipt, error} = await send(message);
            return {isError: Boolean(error), content: [{type: 'text' as const, text: error || receipt}]};
        });
}

export function busSendTool(grant: string) {
    const parts = grant.split('@');
    const [ai, endpoint] = parts;
    if (parts.length !== 2 || !ai || !name.test(ai) || !endpoint ||
        !/^127\.0\.0\.1:[1-9]\d{0,4}$/u.test(endpoint) || Number(endpoint.split(':')[1]) > 65535)
        throw new Error('Invalid message bus send grant.');
    return tool(sendName, 'Send a message to a peer from your own registered bus name.',
        {to: z.string().regex(name), subject: subjectLine(), body: z.string().max(1024 * 1024),
            reply_to: z.string().regex(/^\d+-\d+$/u).optional()},
        async ({to, subject, body, reply_to}) => {
            const home = homedir();
            const result = await new Promise<string>((resolve, reject) => {
                const child = spawn(join(home, '.local/bin/nova-secrets'), ['exec', '--only', 'NOVA_BUS_PASSWORD', '--',
                    join(home, '.local/bin/nova-bus'), 'send', '--as', ai, '--to', to,
                    ...(reply_to ? ['--re', reply_to] : []), '--', subject, '-'], {
                    cwd: home, env: {HOME: home, PATH: '/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin',
                        NOVA_BUS_USER: 'bus', NOVA_BUS_REDIS: endpoint}, timeout: 15000,
                    stdio: ['pipe', 'pipe', 'ignore']});
                let output = '';
                child.stdout.on('data', (chunk: Buffer) => { output = (output + chunk.toString()).slice(-4096); });
                child.once('error', reject);
                child.once('close', code => {
                    if (code === 0) resolve(output.trim());
                    else reject(new Error('Send returned no receipt. Check bus presence for the sender and recipient.'));
                });
                child.stdin.on('error', () => { /* close supplies the authoritative command result */ });
                child.stdin.end(body + '\n');
            });
            return {content: [{type: 'text' as const, text: result}]};
        });
}
