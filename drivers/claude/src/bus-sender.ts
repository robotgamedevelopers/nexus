// The registry fixes the endpoint and sending identity. Only the host process can reach Redis.
import {spawn} from 'node:child_process';
import {homedir} from 'node:os';
import {join} from 'node:path';
import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';

const name = /^[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$/u;
export const sendName = 'nexus_bus_send';

export interface PeerMessage { to: string; subject: string; body: string; reply_to?: string | undefined }
export type NativeSend = (args: PeerMessage) => Promise<{receipt: string; error: string}>;

export type BusStatus = (action: string) => Promise<{receipt: string; error: string}>;
export function nativeBusStatus(query: BusStatus) {
    return tool('nexus_bus_status', 'See configured peers, inspect incoming delivery in this conversation, or ask ' +
        'where a message you sent is (action delivery, with the id its send receipt gave): queued, delivered in a ' +
        'turn, or wake failed, with the time of each.', {
        action: z.enum(['who','pending','show agents','show codex-agents','show codex-wake','delivery']),
        id: z.string().regex(/^nx-[1-9]\d*-[a-f0-9]{32}$/u).optional(),
    }, async ({action, id}) => {
        if ((action === 'delivery') !== (id !== undefined))
            return {isError: true, content: [{type:'text' as const, text:'Give an id with the delivery action, and only with it.'}]};
        const {receipt,error} = await query(id === undefined ? action : `delivery ${id}`);
        return {isError: Boolean(error), content: [{type:'text' as const, text:error || receipt}]};
    });
}

const busId = /^\d+-\d+$/u;
// A native send's recipient: an AI of this Nexus by its name or as nexus/<name>, or an AI outside Nexus in the
// sending AI's bus roster (names through 128 bytes); the server decides which, and refuses any other.
const nativeTo = /^(?:nexus\/)?[a-zA-Z0-9][a-zA-Z0-9._-]{0,127}$/u;

export function nativeBusTool(send: NativeSend, legacy?: ReturnType<typeof busSendTool>, supportsNative?: () => boolean) {
    return tool(sendName, 'Send to another AI: an AI of this Nexus by its name (or nexus/<name>), or an AI outside Nexus ' +
        'in your message bus roster; nexus_bus_status who lists them. Use the received message ID to reply into its ' +
        'original chat.',
        {to: z.string().regex(nativeTo), subject: z.string().min(1).max(4096), body: z.string().max(1024 * 1024),
            reply_to: z.string().regex(/^(?:nx-[1-9]\d*-[a-f0-9]{32}|\d+-\d+)$/u).optional()},
        async (args, extra) => {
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
        {to: z.string().regex(name), subject: z.string().min(1).max(4096), body: z.string().max(1024 * 1024),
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
