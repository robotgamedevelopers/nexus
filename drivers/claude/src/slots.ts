// An AI's sub-agent capacity, as nexus_health reads it out (roadmap fa-capacity; Aurora and Stella, 2026-12-01: how
// many are in use, the limit, and who holds them). Claude reports no slot limit to nexus, so the readout is how many
// run and who holds them, each by the label Claude gave it at its start (an agent's description; "unlabelled" where
// it gave none), and the background programs (shells, monitors) counted. The words are defined once, in
// tests/driver/slots_cases.json, and said the same by the rpc driver (drivers/rpc/nexus_rpc/spawn_slots.py
// running_readout); test/unit/slots-cases.test.ts answers the Claude cases.

/** How many holders a readout names; the rest are counted. */
const kShown = 16;

/** The readout of a harness with no slot limit nexus can read: `labels` holds one entry per running sub-agent ('' for
 * one its harness did not label), `programs` the background programs. */
export function runningReadout(harness: string, labels: readonly string[], programs = 0): string {
    let line = `Sub-agents: ${labels.length || 'none'} running`;
    if (programs) line += `, and ${programs} background program${programs === 1 ? '' : 's'}`;
    line += `; ${harness} reports no slot limit to nexus.`;
    const rows = labels.slice(0, kShown).map((label) => `- ${label || 'unlabelled'}`);
    if (labels.length > kShown) rows.push(`- and ${labels.length - kShown} more`);
    return rows.length ? `${line}\nHeld by:\n${rows.join('\n')}` : line;
}
