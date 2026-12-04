// nexus_health (roadmap fa-health; Aurora, 2026-12-01: one short call before long work): are the AI's tools up, does
// the bus deliver, and its sub-agent slots. The words are defined once, in tests/driver/health_cases.json, and said
// the same by the rpc driver (drivers/rpc/nexus_rpc/health.py health_text); test/unit/health-cases.test.ts answers the
// Claude cases. The driver asks the bus and reads the slots (Driver.health); nothing here does I/O.

import {tool} from '@anthropic-ai/claude-agent-sdk';

import {served} from './served.js';

/** What the driver learned of the bus: the server's answer to a pending query, or the kind of bus the AI has when
 * there is none to ask (native: it sends natively on a server that answers no bus query; sender: it sends over the
 * message bus; none). */
export type HealthBus = {kind: 'query'; error: boolean; text: string} | {kind: 'native'} | {kind: 'sender'} | {kind: 'none'};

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
 * tool-link.ts); capacity is the slots' readout. */
export function healthText(drops: readonly (readonly [string, string])[], bus: HealthBus, capacity: string): string {
    let tools = 'Tools: up (this call came over them).';
    const last = drops.at(-1);
    if (last) tools += ` They dropped and came back ${drops.length} time${drops.length === 1 ? '' : 's'} on this host; the last cause: ${last[0]}.`;
    return [tools, busLine(bus), capacity].join('\n');
}

/** The nexus_health tool: `answer` is the driver's (Driver.health). */
export function healthTool(answer: () => Promise<string>) {
    return tool(...served('nexus_health'), async () => ({content: [{type: 'text' as const, text: await answer()}]}));
}
