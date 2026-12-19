// The agents a Claude Code workflow runs (the Workflow tool), for the count of child agents (re-29452ec5: each workflow
// counted as one background program and the agents inside it were not counted, so a strip of about 14 pips read as 10
// children when some 60 agents ran). Claude Code registers a workflow as one task (task_type local_workflow) and gives
// its agents no task of their own: no task_started, no task_notification (sdk.d.ts parent_task_id: "an agent inside a
// workflow" has no task_id). What it does say of them is the workflow's progress, the whole list each time, on the
// workflow task's task_progress as `workflow_progress` (Claude Code 2.1.322's own emitting code, which sdk.d.ts does
// not type): one `workflow_agent` entry per agent, by index, with its label, model and state. An agent runs when its
// state is "progress", or "start" and it is not still queued (queuedAt with no startedAt): the rule Claude Code's own
// tasks panel counts running agents by. Pure.

/** One agent a workflow runs now: its label (the script's agent() label, or "agent N"), and the model it runs. */
export interface WorkflowAgent {
    label: string;
    model: string;
}

/** The agents running in a workflow's progress list, by index; undefined when `progress` is no list (a task_progress
 * that carried none says nothing of them, so what was read before stands). */
export function runningWorkflowAgents(progress: unknown): WorkflowAgent[] | undefined {
    if (!Array.isArray(progress)) return undefined;
    const byIndex = new Map<number, WorkflowAgent>();
    for (const entry of progress as unknown[]) {
        if (typeof entry !== 'object' || entry === null) continue;
        const e = entry as {type?: unknown; index?: unknown; state?: unknown; label?: unknown; model?: unknown;
            queuedAt?: unknown; startedAt?: unknown};
        const index = e.index;
        if (e.type !== 'workflow_agent' || typeof index !== 'number' || !Number.isSafeInteger(index)) continue;
        const queued = e.queuedAt !== undefined && e.startedAt === undefined;
        if (e.state === 'progress' || (e.state === 'start' && !queued)) {
            byIndex.set(index, {
                label: typeof e.label === 'string' && e.label.trim() !== '' ? e.label : `agent ${String(index)}`,
                model: typeof e.model === 'string' ? e.model : '',
            });
        } else {
            byIndex.delete(index);
        }
    }
    return [...byIndex.entries()].sort((a, b) => a[0] - b[0]).map(([, agent]) => agent);
}

/** A workflow task's own label: the name its script's meta gives it (task_started workflow_name), else its description. */
export function workflowLabel(name: string | undefined, description: string): string {
    const said = (name ?? '').trim() !== '' ? (name ?? '') : description;
    return said.trim() === '' ? 'workflow' : `workflow: ${said}`;
}
