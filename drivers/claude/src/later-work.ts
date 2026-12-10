// Later work a stop could not clear (Glenn, 2026-12-10: "If the AI has any tasks or timers set in their own harness for
// the session being stopped, they are cleared on /stop"; "It means stop everything. The only thing not done is clearing
// the context."). nexus clears what Claude Code keeps in its own process (session crons, /loop wakeups, background
// tasks and sub-agents) by ending the driver after the person's stop and resuming the session with the next prompt
// (Supervisor::blankSlate, retire). Two kinds outlive that process, so no stop could clear them, and they are refused
// before they are made:
//   - a durable cron (CronCreate with durable: true), which Claude Code keeps in the project's
//     .claude/scheduled_tasks.json and fires again in whatever session starts there next;
//   - a remote trigger (RemoteTrigger), which runs on Anthropic's side, out of reach of this machine.
// The refusal says what to use instead: a session cron, or nexus's own timers, which every stop cancels.

const kInstead = 'Use a session cron (CronCreate with durable false, which ends with this session) or nexus\'s own '
    + 'timers (nexus_bus_send to yourself with at, in or every), which the person\'s stop cancels.';

/** Why `tool` with `input` is refused as later work no stop could clear; undefined when it is not. */
export function laterWorkRefusal(tool: string, input: Record<string, unknown>): string | undefined {
    if (tool === 'CronCreate' && input['durable'] === true) {
        return 'nexus refuses durable crons: the person\'s stop must clear every task and timer an AI set, and a '
            + 'durable cron outlives the session and comes back in the next one. ' + kInstead;
    }
    if (tool === 'RemoteTrigger') {
        return 'nexus refuses remote triggers: they run outside this machine, where the person\'s stop cannot reach '
            + 'them. ' + kInstead;
    }
    return undefined;
}
