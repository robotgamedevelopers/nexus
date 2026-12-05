// How many sub-agents an AI runs at once, handed to Claude (Glenn, 2026-12-05: "I would like you to do this, when you
// run claude inside nexus. Also, for all other AIs. They should each have 32 max (this should be configurable).").
// The server gives the driver --max-subagents <n> (ais.json max_subagents, 32 unless it says; docs/accounts.md "How
// many sub-agents an AI runs"); Claude takes it as CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS in its environment (read from
// Claude 2.1.337, whose own default is 20). The cases, the same for every harness, are
// tests/driver/subagent_limit_cases.json (test/unit/subagent-limit-cases.test.ts). Pure.

/** The sub-agents an AI runs at once when the server gives no --max-subagents (an older server), and the most. */
export const kDefaultMaxSubagents = 32;
export const kMostMaxSubagents = 1024;

/** Claude's own setting for it. */
export const kClaudeSubagentVariable = 'CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS';

/** A --max-subagents value as a whole number from 1 to kMostMaxSubagents, or undefined. */
export function parseMaxSubagents(value: string): number | undefined {
    if (!/^\d{1,4}$/.test(value)) return undefined;
    const n = Number(value);
    return n >= 1 && n <= kMostMaxSubagents ? n : undefined;
}

/** `env` with the limit Claude takes: what goes into the environment the harness gets (main.ts harnessEnv). */
export function withSubagentLimit(env: Readonly<Record<string, string>>, limit: number): Record<string, string> {
    return { ...env, [kClaudeSubagentVariable]: String(limit) };
}
