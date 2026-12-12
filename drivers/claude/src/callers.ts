import type { HookCallbackMatcher, HookEvent } from '@anthropic-ai/claude-agent-sdk';

// Who in a session made a nexus_secrets call: the AI's own session, or one of its sub-agents. nexus_secrets is an
// in-process tool (driver.ts secretMcpServer), so the session and its sub-agents reach it through the same server and
// the request says nothing trustworthy of who sent it. Claude stamps each call itself, outside anything the model
// writes: its PreToolUse hook input carries agent_id only for a sub-agent's call, and the tools/call it sends carries
// the call's tool use id in _meta ("claudecode/toolUseId"). The hook records the one by the other; the vault tool
// takes the record for its call and hands the helper kCallerMain or kCallerChild as its last argument, and the helper
// refuses exec for anything but kCallerMain (tools/secrets/mcp.go sessionItself), as the v2 broker's policy refuses a
// child (app/broker/policy.cpp v2-secrets-exec-scope). A call the hook did not record is a child's: it fails closed.

export const kCallerMain = 'caller=main';
export const kCallerChild = 'caller=child';

type Hooks = Partial<Record<HookEvent, HookCallbackMatcher[]>>;

/** The names Claude gives the tool: its MCP name, and the alias the driver serves it by (main.ts toolAliases). */
const kSecretsTools = new Set(['mcp__nexus__nexus_secrets', 'nexus_secrets']);

export class Callers {
    /** The most calls held between the hook and the handler; past it the oldest goes, and reads as a child's. */
    static readonly kMost = 1024;
    private readonly byCall = new Map<string, boolean>();  // tool use id -> a sub-agent made it

    /** The hook's record of one call: `agentId` is the hook input's agent_id, which Claude sets only in a sub-agent. */
    note(toolUseId: string | undefined, agentId: unknown): void {
        if (typeof toolUseId !== 'string' || toolUseId === '') return;
        this.byCall.delete(toolUseId);
        this.byCall.set(toolUseId, agentId !== undefined);
        for (const oldest of this.byCall.keys()) {
            if (this.byCall.size <= Callers.kMost) break;
            this.byCall.delete(oldest);
        }
    }

    /** The caller word for the call a handler's `extra` belongs to, taken once: kCallerMain only when the hook saw the
     * call and no sub-agent made it. */
    take(extra: unknown): string {
        const meta = (extra as {_meta?: unknown} | undefined)?._meta;
        const id = typeof meta === 'object' && meta !== null ? (meta as Record<string, unknown>)['claudecode/toolUseId'] : undefined;
        if (typeof id !== 'string') return kCallerChild;
        const child = this.byCall.get(id);
        this.byCall.delete(id);
        return child === false ? kCallerMain : kCallerChild;
    }
}

/** The driver's one record, shared by the hook (main.ts) and the vault tool (vault.ts). */
export const callers = new Callers();

/** The PreToolUse hook that records who made each nexus_secrets call. It decides nothing: the helper does. */
export function callerHooks(c: Callers): Hooks {
    return {
        PreToolUse: [{
            hooks: [async (input, toolUseID) => {
                if (input.hook_event_name === 'PreToolUse' && kSecretsTools.has(input.tool_name)) {
                    c.note(input.tool_use_id || toolUseID, input.agent_id);
                }
                return Promise.resolve({});
            }],
        }],
    };
}

/** `hooks` (the wall's, or the root rule's for an AI with no sandbox) with the caller hook first. */
export function withCallerHooks(hooks: Hooks | undefined, c: Callers = callers): Hooks {
    return {...hooks, PreToolUse: [...(callerHooks(c).PreToolUse ?? []), ...(hooks?.PreToolUse ?? [])]};
}
