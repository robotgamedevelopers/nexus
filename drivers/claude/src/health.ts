// nexus_health (roadmap fa-health, t-fh-status-meter; Aurora, 2026-12-01: one short call before long work): are the
// AI's tools up, does the bus deliver, its sub-agent slots, and the session status meter (context, tokens, cost, quota).
// The words are defined once, in tests/driver/health_cases.json, and said the same by the rpc driver
// (drivers/rpc/nexus_rpc/health.py health_text); test/unit/health-cases.test.ts answers the Claude cases. The driver
// asks the bus and reads the slots (Driver.health); nothing here does I/O.

import {tool} from '@anthropic-ai/claude-agent-sdk';

import {served} from './served.js';

export interface MeterTokens {
    input: number;
    output: number;
    cached_read?: number | undefined;
    cached_write?: number | undefined;
}

export interface MeterQuota {
    minutes: number;
    used_percent: number;
    model?: string | undefined;
}

export interface MeterSnapshot {
    context_used?: number | undefined;
    context_window?: number | undefined;
    tokens?: MeterTokens | undefined;
    cost_usd?: number | undefined;
    quota?: readonly MeterQuota[] | undefined;
}

/** What the driver learned of the bus: the server's answer to a pending query, or the kind of bus the AI has when
 * there is none to ask (native: it sends natively on a server that answers no bus query; sender: it sends over the
 * message bus; none). */
export type HealthBus = {kind: 'query'; error: boolean; text: string} | {kind: 'native'} | {kind: 'sender'} | {kind: 'none'};

function isWhole(n: unknown): n is number {
    return typeof n === 'number' && Number.isSafeInteger(n);
}

/** Format a non-negative token count concisely (`999`, `15.4k`, `1.2M`). */
export function fmtTokens(n: number): string {
    if (n < 1000) return String(n);
    let tenths: number;
    let unit: string;
    if (n >= 999950) {
        tenths = Math.floor((n + 50000) / 100000);
        unit = 'M';
    } else {
        tenths = Math.floor((n + 50) / 100);
        unit = 'k';
    }
    const whole = Math.floor(tenths / 10);
    const frac = tenths % 10;
    return frac === 0 ? `${whole}${unit}` : `${whole}.${frac}${unit}`;
}

/** Format a non-negative USD cost with small-amount precision (`$0.00`, `$0.42`, `$0.0002`, `<$0.0001`). */
export function fmtCost(usd: number): string {
    if (usd === 0) return '$0.00';
    if (usd >= 0.01) {
        const cents = Math.floor(usd * 100 + 0.5);
        return `$${Math.floor(cents / 100)}.${String(cents % 100).padStart(2, '0')}`;
    }
    const tenK = Math.floor(usd * 10000 + 0.5);
    if (tenK === 0) return '<$0.0001';
    let raw = `${Math.floor(tenK / 10000)}.${String(tenK % 10000).padStart(4, '0')}`;
    const minLen = raw.indexOf('.') + 3;
    while (raw.length > minLen && raw.endsWith('0')) raw = raw.slice(0, -1);
    return `$${raw}`;
}

function quotaText(minutes: number, model: string, usedPercent: number): string {
    const span = minutes % 1440 === 0 ? `${Math.floor(minutes / 1440)}d` : minutes % 60 === 0 ? `${Math.floor(minutes / 60)}h` : `${minutes}m`;
    const pct = Math.max(0, Math.floor(usedPercent + 0.5));
    const label = model ? `${span} ${model}` : span;
    return pct > 100 ? `${label} ${pct}% used` : `${label} ${100 - pct}% left`;
}

/** Render the one-line Meter readout from observed telemetry without inventing absent fields. */
export function meterLine(meter?: MeterSnapshot): string {
    if (meter === undefined) return 'Meter: no usage reported yet.';
    const parts: string[] = [];
    const hasUsed = isWhole(meter.context_used) && meter.context_used >= 0;
    const hasWindow = isWhole(meter.context_window) && meter.context_window > 0;
    if (hasUsed && hasWindow && meter.context_used !== undefined && meter.context_window !== undefined) {
        const pct = Math.floor((meter.context_used * 100 + Math.floor(meter.context_window / 2)) / meter.context_window);
        parts.push(`context ${fmtTokens(meter.context_used)}/${fmtTokens(meter.context_window)} (${pct}%)`);
    } else if (hasUsed && meter.context_used !== undefined) {
        parts.push(`context ${fmtTokens(meter.context_used)}`);
    } else if (hasWindow && meter.context_window !== undefined) {
        parts.push(`context window ${fmtTokens(meter.context_window)}`);
    }

    const t = meter.tokens;
    if (t !== undefined && isWhole(t.input) && t.input >= 0 && isWhole(t.output) && t.output >= 0) {
        const read = isWhole(t.cached_read) && t.cached_read >= 0 ? t.cached_read : 0;
        const write = isWhole(t.cached_write) && t.cached_write >= 0 ? t.cached_write : 0;
        const cached = read + write;
        parts.push(cached > 0
            ? `tokens ${fmtTokens(t.input)} in (${fmtTokens(cached)} cached), ${fmtTokens(t.output)} out`
            : `tokens ${fmtTokens(t.input)} in, ${fmtTokens(t.output)} out`);
    }

    if (typeof meter.cost_usd === 'number' && Number.isFinite(meter.cost_usd) && meter.cost_usd >= 0) {
        parts.push(`cost ${fmtCost(meter.cost_usd)}`);
    }

    if (meter.quota !== undefined && meter.quota.length > 0) {
        const rows: {minutes: number; model: string; usedPercent: number}[] = [];
        for (const q of meter.quota) {
            if (isWhole(q.minutes) && q.minutes >= 1 && Number.isFinite(q.used_percent) && q.used_percent >= 0) {
                rows.push({minutes: q.minutes, model: q.model ?? '', usedPercent: q.used_percent});
            }
        }
        if (rows.length > 0) {
            rows.sort((a, b) => (a.minutes - b.minutes) || (a.model < b.model ? -1 : a.model > b.model ? 1 : 0));
            parts.push(`quota ${rows.map((r) => quotaText(r.minutes, r.model, r.usedPercent)).join(', ')}`);
        }
    }

    if (parts.length === 0) return 'Meter: no usage reported yet.';
    return `Meter: ${parts.join('; ')}.`;
}

export function busLine(bus: HealthBus): string {
    switch (bus.kind) {
    case 'query': {
        const said = bus.text.split('\n', 1)[0] ?? '';
        if (bus.error) return `Bus: not answering: ${said.replace(/\.+$/u, '')}.`;
        // "Waiting 3 (2 in driver, oldest 18m)": the count, then what the server says of where they are.
        const rest = said.startsWith('Waiting ') ? said.slice('Waiting '.length) : said;
        const at = rest.indexOf(' (');
        const count = at < 0 ? rest : rest.slice(0, at);
        const where = at < 0 ? '' : rest.slice(at);
        return `Bus: delivering; ${count} message${count === '1' ? '' : 's'} waiting for this turn${where}.`;
    }
    case 'native':
        return 'Bus: nexus_bus_send is yours; delivery is not checked here (this nexus server answers no bus query: update it).';
    case 'sender':
        return 'Bus: you send over the message bus (nexus_bus_send); delivery is not checked here.';
    case 'none':
        return 'Bus: none for this AI.';
    }
}

/** The whole answer: drops are the [cause, outcome] of each time the tools dropped and came back on this host, oldest
 * first (for Claude, each time Claude Code marked its in-process nexus server failed and a reconnect brought it back:
 * tool-link.ts); capacity is the slots' readout; meter is the live session telemetry snapshot. */
export function healthText(drops: readonly (readonly [string, string])[], bus: HealthBus, capacity: string, meter?: MeterSnapshot): string {
    let tools = 'Tools: up (this call came over them).';
    const last = drops.at(-1);
    if (last) tools += ` They dropped and came back ${drops.length} time${drops.length === 1 ? '' : 's'} on this host; the last cause: ${last[0]}.`;
    return [tools, busLine(bus), capacity, meterLine(meter)].join('\n');
}

/** The nexus_health tool: `answer` is the driver's (Driver.health). */
export function healthTool(answer: () => Promise<string>) {
    return tool(...served('nexus_health'), async () => ({content: [{type: 'text' as const, text: await answer()}]}));
}
