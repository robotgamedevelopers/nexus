// The status vocabulary every driver speaks (docs/driver-protocol.md `status`; src/driver/status.h): what the AI is
// doing now, in Rex's words (Glenn, 2026-12-05: "Let's learn what we can from rex and incorporate its good ideas"). The
// driver says it from the lines it already writes, so the server reads one typed state for every harness: a turn that
// opens is working; one that ends well is done, stopped is idle; an error is blocked, on auth (no login it can use),
// credits (a usage or model limit, with the reset time the harness named) or an error in the harness's own words (its
// cause), never a cause the driver made up. drivers/rpc/nexus_rpc/status.py is the same rules for every other harness;
// tests/driver/status_cases.json holds both to them. Written only to a server whose `server` line named "status". Pure.

import type { DriverMessage, ErrorCode } from './protocol.js';

export type StatusState = 'idle' | 'working' | 'done' | 'blocked';
export type BlockedKind = 'auth' | 'permission' | 'question' | 'credits' | 'error';

/** The longest msg, in bytes (kMaxStatusMsg). */
export const kMaxStatusMsg = 400;

export interface StatusLine {
    kind: 'status';
    state: StatusState;
    blocked_on?: BlockedKind;
    msg?: string;
    resets_at?: number;
}

/** What an error of `code` blocks on; undefined for a notice or a protocol refusal, which block nothing. */
export function blockedOn(code: ErrorCode): BlockedKind | undefined {
    switch (code) {
        case 'no-credential': return 'auth';
        case 'usage-limit':
        case 'model-limit': return 'credits';
        case 'protocol':
        case 'session-not-found': return undefined;
        default: return 'error';
    }
}

/** `text` as one line of at most kMaxStatusMsg bytes, cut between characters. */
export function oneLine(text: string): string {
    const isBreak = (c: number): boolean => c < 0x20 || (c >= 0x7f && c <= 0x9f) || c === 0x2028 || c === 0x2029;
    let joined = '';
    let inBreak = false;
    for (const ch of text) {
        if (isBreak(ch.codePointAt(0) ?? 0)) {
            if (!inBreak) joined += ' ';
            inBreak = true;
        } else {
            joined += ch;
            inBreak = false;
        }
    }
    const enc = new TextEncoder();
    let line = '';
    let bytes = 0;
    for (const ch of joined.trim()) {
        bytes += enc.encode(ch).length;
        if (bytes > kMaxStatusMsg) break;
        line += ch;
    }
    return line;
}

export class StatusVoice {
    private said: string | undefined;
    private saidState: StatusState | undefined;
    private pending: StatusLine | undefined;    // the open turn's error, said at its done
    private open = false;

    /** A turn opened: working. */
    opened(): StatusLine[] {
        this.open = true;
        this.pending = undefined;
        return this.say({ kind: 'status', state: 'working' });
    }

    /** The driver wrote `m`: the status lines to write after it, if its state changed. */
    wrote(m: DriverMessage): StatusLine[] {
        switch (m.kind) {
            case 'error': {
                const on = blockedOn(m.code);
                if (on === undefined) return [];
                const line: StatusLine = { kind: 'status', state: 'blocked', blocked_on: on };
                const msg = oneLine(m.cause);
                if (msg !== '') line.msg = msg;
                if (on === 'credits' && m.resets_at !== undefined) line.resets_at = m.resets_at;
                if (m.turn !== undefined && this.open) {
                    this.pending = line;
                    return [];
                }
                return this.say(line);
            }
            case 'done': {
                this.open = false;
                const pending = this.pending;
                this.pending = undefined;
                if (m.outcome === 'ok') return this.say({ kind: 'status', state: 'done' });
                if (m.outcome === 'stopped') return this.say({ kind: 'status', state: 'idle' });
                return this.say(pending ?? { kind: 'status', state: 'blocked', blocked_on: 'error' });
            }
            case 'busy':
                if (this.open) return [];
                if (m.busy) return this.say({ kind: 'status', state: 'working' });
                // The harness's own work ended: idle, unless what it said before (done, blocked) still stands.
                return this.saidState === 'working' ? this.say({ kind: 'status', state: 'idle' }) : [];
            default:
                return [];
        }
    }

    private say(line: StatusLine): StatusLine[] {
        const text = JSON.stringify(line);
        if (text === this.said) return [];
        this.said = text;
        this.saidState = line.state;
        return [line];
    }
}
