// The AI's connection to its nexus tools (roadmap fa-reconnect; Aurora, 2026-12-01: "no hours with every tool dead"),
// the same on every harness. Claude's nexus tools are an in-process MCP server (driver.ts nexusMcpServer): the driver
// runs them, and Claude Code reaches them over its control channel. Claude Code still keeps a status for that server,
// and one marked failed gives the AI no nexus tool. At each turn's start the driver reads that status, and a failed
// server is reconnected (reconnectMcpServer); one that stays failed is brought back in a new Claude process, this turn
// (Driver.begin). The rpc driver does the same for Codex, Grok, Antigravity and Muse (drivers/rpc/nexus_rpc/
// tool_link.py; models/ToolLink.tla). The AI is told in one line, the same words on every harness, defined once in
// tests/driver/tool_link_cases.json (test/unit/tool-link-cases.test.ts answers the Claude cases). Nothing here does I/O
// but through the harness it is given.

import type {McpServerStatus} from '@anthropic-ai/claude-agent-sdk';

/** The name the driver gives its tools' server (main.ts mcpServers). */
export const kNexusServer = 'nexus';

/** How the tools came back: inside the same harness process, or in a new one, this turn. */
export type ToolLinkOutcome = 'reconnected' | 'new-host';

/** The one line the AI is given with the turn whose start brought its tools back (tool_link_cases.json). */
export function toolLinkNote(outcome: ToolLinkOutcome, cause: string): string {
    if (outcome === 'reconnected') {
        return `nexus: your connection to the nexus tools dropped (${cause}) and nexus reconnected it; a call that was running when it dropped got no answer, so run it again if you still need it.`;
    }
    return `nexus: your connection to the nexus tools dropped (${cause}) and your harness could not reconnect it inside its process, so nexus started this turn in a new one with the tools back; a call that was running when it dropped got no answer, and what ran in the old process (its sub-agents among them) ended, so run again what you still need.`;
}

/** What the driver uses of the SDK's Query to see and mend its tools' connection. */
export interface ToolStatus {
    mcpServerStatus(): Promise<McpServerStatus[]>;
    reconnectMcpServer?: (serverName: string) => Promise<void>;
}

/** Whether the nexus server is down, by Claude Code's own status: only one it marks failed. Starting (pending) is not
 * down, and a status with no nexus server says nothing either way. */
function failed(statuses: readonly McpServerStatus[]): McpServerStatus | undefined {
    return statuses.find((s) => s.name === kNexusServer && s.status === 'failed');
}

function oneLine(text: string): string {
    return text.split(/\s+/u).filter(Boolean).join(' ').slice(0, 300);
}

/**
 * At a turn's start: reads the nexus server's status, and a failed one is reconnected. Answers undefined when the
 * tools are up; else why they dropped and whether the reconnect brought them back ('reconnected') or a new process
 * must ('new-host'). `log` is the server's log: every drop is said there with its cause and what was done.
 */
export async function toolsBack(harness: ToolStatus, log: (line: string) => void): Promise<{outcome: ToolLinkOutcome; cause: string} | undefined> {
    let down: McpServerStatus | undefined;
    try {
        down = failed(await harness.mcpServerStatus());
    } catch (e) {
        log(`nexus-claude-driver: Claude did not say whether its nexus tools are up: ${oneLine(e instanceof Error ? e.message : String(e))}`);
        return undefined;
    }
    if (down === undefined) return undefined;
    const cause = `the connection ended: Claude marked the nexus tools failed${down.error ? `: ${oneLine(down.error)}` : ''}`;
    if (harness.reconnectMcpServer !== undefined) {
        try {
            await harness.reconnectMcpServer(kNexusServer);
            if (failed(await harness.mcpServerStatus()) === undefined) {
                log(`nexus-claude-driver: the AI's nexus tools were down (${cause}); reconnected`);
                return {outcome: 'reconnected', cause};
            }
        } catch (e) {
            log(`nexus-claude-driver: Claude refused to reconnect the nexus tools: ${oneLine(e instanceof Error ? e.message : String(e))}`);
        }
    }
    log(`nexus-claude-driver: the AI's nexus tools are down (${cause}) and did not reconnect; a new Claude process takes over this turn`);
    return {outcome: 'new-host', cause};
}
