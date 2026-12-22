// The words the Claude driver adds to the AI's startup context itself (main.ts), named so the prefix measure
// (test/unit/prefix.test.ts) counts what is really sent. The launcher's text and the setup guide and file rule are
// the other parts (docs/accounts.md, "What an AI starts with").

/** Where the AI listens on the message bus: the hook to run under Monitor. */
export function busHookLine(bin: string, ai: string): string {
    return 'To listen on the message bus use Monitor with "' + bin + '" hook --as ' + ai + '. Keep the full output for delivery.';
}

export const kPeerLine = 'Peer messages arrive in chat. Use nexus_bus_send to send or reply as yourself. Keep routine sends and their receipts out of the conversation unless the person asks.';

/** How a Claude AI picks its children's model and effort (owner, 2026-12-18: children on any of the AI's models, at
 * any effort, medium by default). Claude Code 2.1.352 has no setting for a sub-agent's default effort (its
 * CLAUDE_CODE_SUBAGENT_* variables are MODEL, MODEL_FORCE and PROMPT_CACHE_TTL), and its Agent tool sets effort only
 * when instructions ask: this line is that instruction. */
export const kClaudeChildLine = 'Give each Agent call the model you choose, and its effort: medium unless you choose another.';

/** The shared words (drivers/rpc/nexus_rpc/child-choice.txt, also every rpc harness's) and how Claude does it. */
export function childChoiceLine(shared: string): string {
    return [shared.trim(), kClaudeChildLine].filter(Boolean).join(' ');
}
